/*
 * Implementation of VERSION.DLL
 *
 * Copyright 1996,1997 Marcus Meissner
 * Copyright 1997 David Cuthbert
 * Copyright 1999 Ulrich Weigand
 * Copyright 2005 Paul Vriens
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
 */

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <sys/types.h>

#include "ntstatus.h"
#include "windef.h"
#include "winbase.h"
#include "winver.h"
#include "winuser.h"
#include "winreg.h"
#include "winnls.h"
#include "winternl.h"
#include "winerror.h"
#include "appmodel.h"

#include "kernelbase.h"
#include "wine/debug.h"
#include "wine/list.h"

WINE_DEFAULT_DEBUG_CHANNEL(ver);

typedef struct
{
    WORD offset;
    WORD length;
    WORD flags;
    WORD id;
    WORD handle;
    WORD usage;
} NE_NAMEINFO;

typedef struct
{
    WORD  type_id;
    WORD  count;
    DWORD resloader;
} NE_TYPEINFO;

struct version_info
{
    DWORD major;
    DWORD minor;
    DWORD build;
};

/***********************************************************************
 * Version Info Structure
 */

typedef struct
{
    WORD  wLength;
    WORD  wValueLength;
    CHAR  szKey[1];
#if 0   /* variable length structure */
    /* DWORD aligned */
    BYTE  Value[];
    /* DWORD aligned */
    VS_VERSION_INFO_STRUCT16 Children[];
#endif
} VS_VERSION_INFO_STRUCT16;

typedef struct
{
    WORD  wLength;
    WORD  wValueLength;
    WORD  wType; /* 1:Text, 0:Binary */
    WCHAR szKey[1];
#if 0   /* variable length structure */
    /* DWORD aligned */
    BYTE  Value[];
    /* DWORD aligned */
    VS_VERSION_INFO_STRUCT32 Children[];
#endif
} VS_VERSION_INFO_STRUCT32;

#define VersionInfoIs16( ver ) \
    ( ((const VS_VERSION_INFO_STRUCT16 *)ver)->szKey[0] >= ' ' )

#define DWORD_ALIGN( base, ptr ) \
    ( (LPBYTE)(base) + ((((LPBYTE)(ptr) - (LPBYTE)(base)) + 3) & ~3) )

#define VersionInfo16_Value( ver )  \
    DWORD_ALIGN( (ver), (ver)->szKey + strlen((ver)->szKey) + 1 )
#define VersionInfo32_Value( ver )  \
    DWORD_ALIGN( (ver), (ver)->szKey + lstrlenW((ver)->szKey) + 1 )

#define VersionInfo16_Children( ver )  \
    (const VS_VERSION_INFO_STRUCT16 *)( VersionInfo16_Value( ver ) + \
                           ( ( (ver)->wValueLength + 3 ) & ~3 ) )
#define VersionInfo32_Children( ver )  \
    (const VS_VERSION_INFO_STRUCT32 *)( VersionInfo32_Value( ver ) + \
                           ( ( (ver)->wValueLength * \
                               ((ver)->wType? 2 : 1) + 3 ) & ~3 ) )

#define VersionInfo16_Next( ver ) \
    (VS_VERSION_INFO_STRUCT16 *)( (LPBYTE)ver + (((ver)->wLength + 3) & ~3) )
#define VersionInfo32_Next( ver ) \
    (VS_VERSION_INFO_STRUCT32 *)( (LPBYTE)ver + (((ver)->wLength + 3) & ~3) )


/***********************************************************************
 * Win8 info, reported if the app doesn't provide compat GUID in the manifest and
 * doesn't have higher OS version in PE header.
 */
static const struct version_info windows8_version_info = { 6, 2, 9200 };

/***********************************************************************
 * Win8.1 info, reported if the app doesn't provide compat GUID in the manifest and
 * OS version in PE header is 8.1 or higher but below 10.
 */
static const struct version_info windows8_1_version_info = { 6, 3, 9600 };


/***********************************************************************
 * Windows versions that need compatibility GUID specified in manifest
 * in order to be reported by the APIs.
 */
static const struct
{
    struct version_info info;
    GUID guid;
} version_data[] =
{
    /* Windows 8.1 */
    {
        { 6, 3, 9600 },
        {0x1f676c76,0x80e1,0x4239,{0x95,0xbb,0x83,0xd0,0xf6,0xd0,0xda,0x78}}
    },
    /* Windows 10 and 11 */
    {
        { 10, 0, 26200 },
        {0x8e0f7a12,0xbfb3,0x4fe8,{0xb9,0xa5,0x48,0xfd,0x50,0xa1,0x5a,0x9a}}
    }
};


/******************************************************************************
 *  init_current_version
 *
 * Initialize the current_version variable.
 *
 * For compatibility, Windows 8.1 and later report Win8 version unless the app
 * has a manifest or higher OS version in the PE optional header
 * that confirms its compatibility with newer versions of Windows.
 *
 */
static RTL_OSVERSIONINFOEXW current_version;

static BOOL CALLBACK init_current_version(PINIT_ONCE init_once, PVOID parameter, PVOID *context)
{
    struct acci
    {
        DWORD ElementCount;
        COMPATIBILITY_CONTEXT_ELEMENT Elements[1];
    } *acci;
    BOOL have_os_compat_elements = FALSE;
    const struct version_info *ver;
    IMAGE_NT_HEADERS *nt;
    SIZE_T req;
    int idx;

    current_version.dwOSVersionInfoSize = sizeof(current_version);
    if (!set_ntstatus( RtlGetVersion(&current_version) )) return FALSE;

    for (idx = ARRAY_SIZE(version_data); idx--;)
        if ( current_version.dwMajorVersion >  version_data[idx].info.major ||
            (current_version.dwMajorVersion == version_data[idx].info.major &&
             current_version.dwMinorVersion >= version_data[idx].info.minor))
            break;

    if (idx < 0) return TRUE;
    ver = &windows8_version_info;

    if (RtlQueryInformationActivationContext(0, NtCurrentTeb()->Peb->ActivationContextData, NULL,
            CompatibilityInformationInActivationContext, NULL, 0, &req) != STATUS_BUFFER_TOO_SMALL
        || !req)
        goto done;

    if (!(acci = HeapAlloc(GetProcessHeap(), 0, req)))
    {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }

    if (RtlQueryInformationActivationContext(0, NtCurrentTeb()->Peb->ActivationContextData, NULL,
            CompatibilityInformationInActivationContext, acci, req, &req) == STATUS_SUCCESS)
    {
        do
        {
            DWORD i;

            for (i = 0; i < acci->ElementCount; i++)
            {
                if (acci->Elements[i].Type != ACTCTX_COMPATIBILITY_ELEMENT_TYPE_OS)
                    continue;

                have_os_compat_elements = TRUE;

                if (IsEqualGUID(&acci->Elements[i].Id, &version_data[idx].guid))
                {
                    ver = &version_data[idx].info;

                    if (ver->major == current_version.dwMajorVersion &&
                        ver->minor == current_version.dwMinorVersion)
                        ver = NULL;

                    idx = 0;  /* break from outer loop */
                    break;
                }
            }
        } while (idx--);
    }
    HeapFree(GetProcessHeap(), 0, acci);

done:
    if (!have_os_compat_elements && current_version.dwMajorVersion >= 10
            && (nt = RtlImageNtHeader(NtCurrentTeb()->Peb->ImageBaseAddress))
            && (nt->OptionalHeader.MajorOperatingSystemVersion > 6
            || (nt->OptionalHeader.MajorOperatingSystemVersion == 6
            && nt->OptionalHeader.MinorOperatingSystemVersion >= 3)))
    {
        if (current_version.dwMajorVersion > 10)
            FIXME("Unsupported current_version.dwMajorVersion %lu.\n", current_version.dwMajorVersion);

        ver = nt->OptionalHeader.MajorOperatingSystemVersion >= 10 ? NULL : &windows8_1_version_info;
    }

    if (ver)
    {
        current_version.dwMajorVersion = ver->major;
        current_version.dwMinorVersion = ver->minor;
        current_version.dwBuildNumber  = ver->build;
    }
    return TRUE;
}


/**********************************************************************
 *  find_entry_by_id
 *
 * Find an entry by id in a resource directory
 * Copied from loader/pe_resource.c
 */
static const IMAGE_RESOURCE_DIRECTORY *find_entry_by_id( const IMAGE_RESOURCE_DIRECTORY *dir,
                                                         WORD id, const void *root,
                                                         DWORD root_size )
{
    const IMAGE_RESOURCE_DIRECTORY_ENTRY *entry;
    int min, max, pos;

    entry = (const IMAGE_RESOURCE_DIRECTORY_ENTRY *)(dir + 1);
    min = dir->NumberOfNamedEntries;
    max = min + dir->NumberOfIdEntries - 1;

    if (max >= (root_size - ((INT_PTR)dir - (INT_PTR)root) - sizeof(*dir)) / sizeof(*entry))
        return NULL;

    while (min <= max)
    {
        pos = (min + max) / 2;
        if (entry[pos].Id == id)
        {
            DWORD offset = entry[pos].OffsetToDirectory;
            if (offset > root_size - sizeof(*dir)) return NULL;
            return (const IMAGE_RESOURCE_DIRECTORY *)((const char *)root + offset);
        }
        if (entry[pos].Id > id) max = pos - 1;
        else min = pos + 1;
    }
    return NULL;
}


/**********************************************************************
 *  find_entry_default
 *
 * Find a default entry in a resource directory
 * Copied from loader/pe_resource.c
 */
static const IMAGE_RESOURCE_DIRECTORY *find_entry_default( const IMAGE_RESOURCE_DIRECTORY *dir,
                                                           const void *root )
{
    const IMAGE_RESOURCE_DIRECTORY_ENTRY *entry;

    entry = (const IMAGE_RESOURCE_DIRECTORY_ENTRY *)(dir + 1);
    return (const IMAGE_RESOURCE_DIRECTORY *)((const char *)root + entry->OffsetToDirectory);
}


/**********************************************************************
 *  push_language
 *
 * push a language onto the list of languages to try
 */
static inline int push_language( WORD *list, int pos, WORD lang )
{
    int i;
    for (i = 0; i < pos; i++) if (list[i] == lang) return pos;
    list[pos++] = lang;
    return pos;
}


/**********************************************************************
 *  find_entry_language
 */
static const IMAGE_RESOURCE_DIRECTORY *find_entry_language( const IMAGE_RESOURCE_DIRECTORY *dir,
                                                            const void *root, DWORD root_size,
                                                            DWORD flags )
{
    const IMAGE_RESOURCE_DIRECTORY *ret;
    WORD list[9];
    int i, pos = 0;

    if (flags & FILE_VER_GET_LOCALISED)
    {
        /* cf. LdrFindResource_U */
        pos = push_language( list, pos, MAKELANGID( LANG_NEUTRAL, SUBLANG_NEUTRAL ) );
        pos = push_language( list, pos, LANGIDFROMLCID( NtCurrentTeb()->CurrentLocale ) );
        pos = push_language( list, pos, GetUserDefaultLangID() );
        pos = push_language( list, pos, MAKELANGID( PRIMARYLANGID(GetUserDefaultLangID()), SUBLANG_NEUTRAL ));
        pos = push_language( list, pos, MAKELANGID( PRIMARYLANGID(GetUserDefaultLangID()), SUBLANG_DEFAULT ));
        pos = push_language( list, pos, GetSystemDefaultLangID() );
        pos = push_language( list, pos, MAKELANGID( PRIMARYLANGID(GetSystemDefaultLangID()), SUBLANG_NEUTRAL ));
        pos = push_language( list, pos, MAKELANGID( PRIMARYLANGID(GetSystemDefaultLangID()), SUBLANG_DEFAULT ));
        pos = push_language( list, pos, MAKELANGID( LANG_ENGLISH, SUBLANG_DEFAULT ) );
    }
    else
    {
        /* FIXME: resolve LN file here */
        pos = push_language( list, pos, MAKELANGID( LANG_ENGLISH, SUBLANG_DEFAULT ) );
    }

    for (i = 0; i < pos; i++) if ((ret = find_entry_by_id( dir, list[i], root, root_size ))) return ret;
    return find_entry_default( dir, root );
}


static DWORD read_data( HANDLE handle, DWORD offset, void *data, DWORD len )
{
    DWORD res;

    SetFilePointer( handle, offset, NULL, FILE_BEGIN );
    if (!ReadFile( handle, data, len, &res, NULL )) res = 0;
    return res;
}

/***********************************************************************
 *           find_ne_resource         [internal]
 */
static BOOL find_ne_resource( HANDLE handle, DWORD *resLen, DWORD *resOff )
{
    const WORD typeid = VS_FILE_INFO | 0x8000;
    const WORD resid = VS_VERSION_INFO | 0x8000;
    IMAGE_OS2_HEADER nehd;
    NE_TYPEINFO *typeInfo;
    NE_NAMEINFO *nameInfo;
    DWORD nehdoffset = *resOff;
    LPBYTE resTab;
    DWORD resTabSize;
    int count;

    /* Read in NE header */
    if (read_data( handle, nehdoffset, &nehd, sizeof(nehd) ) != sizeof(nehd)) return FALSE;

    resTabSize = nehd.ne_restab - nehd.ne_rsrctab;
    if ( !resTabSize )
    {
        TRACE("No resources in NE dll\n" );
        return FALSE;
    }

    /* Read in resource table */
    resTab = HeapAlloc( GetProcessHeap(), 0, resTabSize );
    if ( !resTab ) return FALSE;

    if (read_data( handle, nehd.ne_rsrctab + nehdoffset, resTab, resTabSize ) != resTabSize)
    {
        HeapFree( GetProcessHeap(), 0, resTab );
        return FALSE;
    }

    /* Find resource */
    typeInfo = (NE_TYPEINFO *)(resTab + 2);
    while (typeInfo->type_id)
    {
        if (typeInfo->type_id == typeid) goto found_type;
        typeInfo = (NE_TYPEINFO *)((char *)(typeInfo + 1) +
                                   typeInfo->count * sizeof(NE_NAMEINFO));
    }
    TRACE("No typeid entry found\n" );
    HeapFree( GetProcessHeap(), 0, resTab );
    return FALSE;

 found_type:
    nameInfo = (NE_NAMEINFO *)(typeInfo + 1);

    for (count = typeInfo->count; count > 0; count--, nameInfo++)
        if (nameInfo->id == resid) goto found_name;

    TRACE("No resid entry found\n" );
    HeapFree( GetProcessHeap(), 0, resTab );
    return FALSE;

 found_name:
    /* Return resource data */
    *resLen = nameInfo->length << *(WORD *)resTab;
    *resOff = nameInfo->offset << *(WORD *)resTab;

    HeapFree( GetProcessHeap(), 0, resTab );
    return TRUE;
}

/***********************************************************************
 *           find_pe_resource         [internal]
 */
static BOOL find_pe_resource( HANDLE handle, DWORD *resLen, DWORD *resOff, DWORD flags )
{
    union
    {
        IMAGE_NT_HEADERS32 nt32;
        IMAGE_NT_HEADERS64 nt64;
    } pehd;
    DWORD pehdoffset = *resOff;
    PIMAGE_DATA_DIRECTORY resDataDir;
    PIMAGE_SECTION_HEADER sections;
    LPBYTE resSection;
    DWORD len, section_size, data_size, resDirSize;
    const void *resDir;
    const IMAGE_RESOURCE_DIRECTORY *resPtr;
    const IMAGE_RESOURCE_DATA_ENTRY *resData;
    int i, nSections;
    BOOL ret = FALSE;

    /* Read in PE header */
    len = read_data( handle, pehdoffset, &pehd, sizeof(pehd) );
    if (len < sizeof(pehd.nt32.FileHeader)) return FALSE;
    if (len < sizeof(pehd)) memset( (char *)&pehd + len, 0, sizeof(pehd) - len );

    switch (pehd.nt32.OptionalHeader.Magic)
    {
    case IMAGE_NT_OPTIONAL_HDR32_MAGIC:
        resDataDir = pehd.nt32.OptionalHeader.DataDirectory + IMAGE_DIRECTORY_ENTRY_RESOURCE;
        break;
    case IMAGE_NT_OPTIONAL_HDR64_MAGIC:
        resDataDir = pehd.nt64.OptionalHeader.DataDirectory + IMAGE_DIRECTORY_ENTRY_RESOURCE;
        break;
    default:
        return FALSE;
    }

    if ( !resDataDir->Size )
    {
        TRACE("No resources in PE dll\n" );
        return FALSE;
    }

    /* Read in section table */
    nSections = pehd.nt32.FileHeader.NumberOfSections;
    sections = HeapAlloc( GetProcessHeap(), 0,
                          nSections * sizeof(IMAGE_SECTION_HEADER) );
    if ( !sections ) return FALSE;

    len = FIELD_OFFSET( IMAGE_NT_HEADERS32, OptionalHeader ) + pehd.nt32.FileHeader.SizeOfOptionalHeader;
    if (read_data( handle, pehdoffset + len, sections, nSections * sizeof(IMAGE_SECTION_HEADER) ) !=
        nSections * sizeof(IMAGE_SECTION_HEADER))
    {
        HeapFree( GetProcessHeap(), 0, sections );
        return FALSE;
    }

    /* Find resource section */
    for ( i = 0; i < nSections; i++ )
        if (    resDataDir->VirtualAddress >= sections[i].VirtualAddress
             && resDataDir->VirtualAddress <  sections[i].VirtualAddress +
                                              sections[i].SizeOfRawData )
            break;

    if ( i == nSections )
    {
        HeapFree( GetProcessHeap(), 0, sections );
        TRACE("Couldn't find resource section\n" );
        return FALSE;
    }

    /* Read in resource section */
    data_size = sections[i].SizeOfRawData;
    section_size = max( data_size, sections[i].Misc.VirtualSize );
    resSection = HeapAlloc( GetProcessHeap(), 0, section_size );
    if ( !resSection )
    {
        HeapFree( GetProcessHeap(), 0, sections );
        return FALSE;
    }

    if (read_data( handle, sections[i].PointerToRawData, resSection, data_size ) != data_size) goto done;
    if (data_size < section_size) memset( (char *)resSection + data_size, 0, section_size - data_size );

    /* Find resource */
    resDir = resSection + (resDataDir->VirtualAddress - sections[i].VirtualAddress);
    resDirSize = section_size - (resDataDir->VirtualAddress - sections[i].VirtualAddress);

    resPtr = resDir;
    resPtr = find_entry_by_id( resPtr, VS_FILE_INFO, resDir, resDirSize );
    if ( !resPtr )
    {
        TRACE("No typeid entry found\n" );
        goto done;
    }
    resPtr = find_entry_by_id( resPtr, VS_VERSION_INFO, resDir, resDirSize );
    if ( !resPtr )
    {
        TRACE("No resid entry found\n" );
        goto done;
    }
    resPtr = find_entry_language( resPtr, resDir, resDirSize, flags );
    if ( !resPtr )
    {
        TRACE("No default language entry found\n" );
        goto done;
    }

    /* Find resource data section */
    resData = (const IMAGE_RESOURCE_DATA_ENTRY*)resPtr;
    for ( i = 0; i < nSections; i++ )
        if (    resData->OffsetToData >= sections[i].VirtualAddress
             && resData->OffsetToData <  sections[i].VirtualAddress +
                                         sections[i].SizeOfRawData )
            break;

    if ( i == nSections )
    {
        TRACE("Couldn't find resource data section\n" );
        goto done;
    }

    /* Return resource data */
    *resLen = resData->Size;
    *resOff = resData->OffsetToData - sections[i].VirtualAddress + sections[i].PointerToRawData;
    ret = TRUE;

 done:
    HeapFree( GetProcessHeap(), 0, resSection );
    HeapFree( GetProcessHeap(), 0, sections );
    return ret;
}


/***********************************************************************
 *           find_version_resource         [internal]
 */
static DWORD find_version_resource( HANDLE handle, DWORD *reslen, DWORD *offset, DWORD flags )
{
    IMAGE_DOS_HEADER mzh;
    WORD magic;

    if (read_data( handle, 0, &mzh, sizeof(mzh) ) != sizeof(mzh)) return 0;
    if (mzh.e_magic != IMAGE_DOS_SIGNATURE) return 0;

    if (read_data( handle, mzh.e_lfanew, &magic, sizeof(magic) ) != sizeof(magic)) return 0;
    *offset = mzh.e_lfanew;

    switch (magic)
    {
    case IMAGE_OS2_SIGNATURE:
        if (!find_ne_resource( handle, reslen, offset )) magic = 0;
        break;
    case IMAGE_NT_SIGNATURE:
        if (!find_pe_resource( handle, reslen, offset, flags )) magic = 0;
        break;
    }
    WARN( "Can't handle %04x files.\n", magic );
    return magic;
}

/******************************************************************************
 *   This function will print via standard TRACE, debug info regarding
 *   the file info structure vffi.
 */
static void print_vffi_debug(const VS_FIXEDFILEINFO *vffi)
{
    BOOL    versioned_printer = FALSE;

    if((vffi->dwFileType == VFT_DLL) || (vffi->dwFileType == VFT_DRV))
    {
        if(vffi->dwFileSubtype == VFT2_DRV_VERSIONED_PRINTER)
            /* this is documented for newer w2k Drivers and up */
            versioned_printer = TRUE;
        else if( (vffi->dwFileSubtype == VFT2_DRV_PRINTER) &&
                 (vffi->dwFileVersionMS != vffi->dwProductVersionMS) &&
                 (vffi->dwFileVersionMS > 0) &&
                 (vffi->dwFileVersionMS <= 3) )
            /* found this on NT 3.51, NT4.0 and old w2k Drivers */
            versioned_printer = TRUE;
    }

    TRACE("structversion=%u.%u, ",
            HIWORD(vffi->dwStrucVersion),LOWORD(vffi->dwStrucVersion));
    if(versioned_printer)
    {
        WORD mode = LOWORD(vffi->dwFileVersionMS);
        WORD ver_rev = HIWORD(vffi->dwFileVersionLS);
        TRACE("fileversion=%lu.%u.%u.%u (%s.major.minor.release), ",
            (vffi->dwFileVersionMS),
            HIBYTE(ver_rev), LOBYTE(ver_rev), LOWORD(vffi->dwFileVersionLS),
            (mode == 3) ? "Usermode" : ((mode <= 2) ? "Kernelmode" : "?") );
    }
    else
    {
        TRACE("fileversion=%u.%u.%u.%u, ",
            HIWORD(vffi->dwFileVersionMS),LOWORD(vffi->dwFileVersionMS),
            HIWORD(vffi->dwFileVersionLS),LOWORD(vffi->dwFileVersionLS));
    }
    TRACE("productversion=%u.%u.%u.%u\n",
          HIWORD(vffi->dwProductVersionMS),LOWORD(vffi->dwProductVersionMS),
          HIWORD(vffi->dwProductVersionLS),LOWORD(vffi->dwProductVersionLS));

    TRACE("flagmask=0x%lx, flags=0x%lx %s%s%s%s%s%s\n",
          vffi->dwFileFlagsMask, vffi->dwFileFlags,
          (vffi->dwFileFlags & VS_FF_DEBUG) ? "DEBUG," : "",
          (vffi->dwFileFlags & VS_FF_PRERELEASE) ? "PRERELEASE," : "",
          (vffi->dwFileFlags & VS_FF_PATCHED) ? "PATCHED," : "",
          (vffi->dwFileFlags & VS_FF_PRIVATEBUILD) ? "PRIVATEBUILD," : "",
          (vffi->dwFileFlags & VS_FF_INFOINFERRED) ? "INFOINFERRED," : "",
          (vffi->dwFileFlags & VS_FF_SPECIALBUILD) ? "SPECIALBUILD," : "");

    TRACE("(");

    TRACE("OS=0x%x.0x%x ", HIWORD(vffi->dwFileOS), LOWORD(vffi->dwFileOS));

    switch (vffi->dwFileOS&0xFFFF0000)
    {
    case VOS_DOS:TRACE("DOS,");break;
    case VOS_OS216:TRACE("OS/2-16,");break;
    case VOS_OS232:TRACE("OS/2-32,");break;
    case VOS_NT:TRACE("NT,");break;
    case VOS_UNKNOWN:
    default:
        TRACE("UNKNOWN(0x%lx),",vffi->dwFileOS&0xFFFF0000);break;
    }

    switch (LOWORD(vffi->dwFileOS))
    {
    case VOS__BASE:TRACE("BASE");break;
    case VOS__WINDOWS16:TRACE("WIN16");break;
    case VOS__WINDOWS32:TRACE("WIN32");break;
    case VOS__PM16:TRACE("PM16");break;
    case VOS__PM32:TRACE("PM32");break;
    default:
        TRACE("UNKNOWN(0x%x)",LOWORD(vffi->dwFileOS));break;
    }

    TRACE(")\n");

    switch (vffi->dwFileType)
    {
    case VFT_APP:TRACE("filetype=APP");break;
    case VFT_DLL:
        TRACE("filetype=DLL");
        if(vffi->dwFileSubtype != 0)
        {
            if(versioned_printer) /* NT3.x/NT4.0 or old w2k Driver  */
                TRACE(",PRINTER");
            TRACE(" (subtype=0x%lx)", vffi->dwFileSubtype);
        }
        break;
    case VFT_DRV:
        TRACE("filetype=DRV,");
        switch(vffi->dwFileSubtype)
        {
        case VFT2_DRV_PRINTER:TRACE("PRINTER");break;
        case VFT2_DRV_KEYBOARD:TRACE("KEYBOARD");break;
        case VFT2_DRV_LANGUAGE:TRACE("LANGUAGE");break;
        case VFT2_DRV_DISPLAY:TRACE("DISPLAY");break;
        case VFT2_DRV_MOUSE:TRACE("MOUSE");break;
        case VFT2_DRV_NETWORK:TRACE("NETWORK");break;
        case VFT2_DRV_SYSTEM:TRACE("SYSTEM");break;
        case VFT2_DRV_INSTALLABLE:TRACE("INSTALLABLE");break;
        case VFT2_DRV_SOUND:TRACE("SOUND");break;
        case VFT2_DRV_COMM:TRACE("COMM");break;
        case VFT2_DRV_INPUTMETHOD:TRACE("INPUTMETHOD");break;
        case VFT2_DRV_VERSIONED_PRINTER:TRACE("VERSIONED_PRINTER");break;
        case VFT2_UNKNOWN:
        default:
            TRACE("UNKNOWN(0x%lx)",vffi->dwFileSubtype);break;
        }
        break;
    case VFT_FONT:
        TRACE("filetype=FONT,");
        switch (vffi->dwFileSubtype)
        {
        case VFT2_FONT_RASTER:TRACE("RASTER");break;
        case VFT2_FONT_VECTOR:TRACE("VECTOR");break;
        case VFT2_FONT_TRUETYPE:TRACE("TRUETYPE");break;
        default:TRACE("UNKNOWN(0x%lx)",vffi->dwFileSubtype);break;
        }
        break;
    case VFT_VXD:TRACE("filetype=VXD");break;
    case VFT_STATIC_LIB:TRACE("filetype=STATIC_LIB");break;
    case VFT_UNKNOWN:
    default:
        TRACE("filetype=Unknown(0x%lx)",vffi->dwFileType);break;
    }

    TRACE("\n");
    TRACE("filedate=0x%lx.0x%lx\n",vffi->dwFileDateMS,vffi->dwFileDateLS);
}

/***********************************************************************
 *           GetFileVersionInfoSizeW         (kernelbase.@)
 */
DWORD WINAPI GetFileVersionInfoSizeW( LPCWSTR filename, LPDWORD handle )
{
    return GetFileVersionInfoSizeExW( FILE_VER_GET_LOCALISED, filename, handle );
}

/***********************************************************************
 *           GetFileVersionInfoSizeA         (kernelbase.@)
 */
DWORD WINAPI GetFileVersionInfoSizeA( LPCSTR filename, LPDWORD handle )
{
    return GetFileVersionInfoSizeExA( FILE_VER_GET_LOCALISED, filename, handle );
}

/******************************************************************************
 *           GetFileVersionInfoSizeExW       (kernelbase.@)
 */
DWORD WINAPI GetFileVersionInfoSizeExW( DWORD flags, LPCWSTR filename, LPDWORD ret_handle )
{
    DWORD len, offset, magic = 1;
    HMODULE hModule;

    TRACE("(0x%lx,%s,%p)\n", flags, debugstr_w(filename), ret_handle );

    if (ret_handle) *ret_handle = 0;

    if (!filename)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return 0;
    }
    if (!*filename)
    {
        SetLastError(ERROR_BAD_PATHNAME);
        return 0;
    }
    if (flags & ~FILE_VER_GET_LOCALISED)
        FIXME("flags 0x%lx ignored\n", flags & ~FILE_VER_GET_LOCALISED);

    if ((hModule = LoadLibraryExW( filename, 0, LOAD_LIBRARY_AS_IMAGE_RESOURCE )))
    {
        HRSRC hRsrc = NULL;
        if (!(flags & FILE_VER_GET_LOCALISED))
        {
            LANGID english = MAKELANGID( LANG_ENGLISH, SUBLANG_DEFAULT );
            hRsrc = FindResourceExW( hModule, (LPWSTR)VS_FILE_INFO,
                                     MAKEINTRESOURCEW(VS_VERSION_INFO), english );
        }
        if (!hRsrc)
            hRsrc = FindResourceW( hModule, MAKEINTRESOURCEW(VS_VERSION_INFO),
                                   (LPWSTR)VS_FILE_INFO );
        if (hRsrc)
        {
            magic = IMAGE_NT_SIGNATURE;
            len = SizeofResource( hModule, hRsrc );
        }
        FreeLibrary( hModule );
    }
    else
    {
        HANDLE handle = CreateFileW( filename, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                     NULL, OPEN_EXISTING, 0, 0 );
        if (handle == INVALID_HANDLE_VALUE) return 0;
        magic = find_version_resource( handle, &len, &offset, flags );
        CloseHandle( handle );
    }

    switch (magic)
    {
    case IMAGE_OS2_SIGNATURE:
        /* We have a 16bit resource.
         *
         * XP/W2K/W2K3 uses a buffer which is more than the actual needed space:
         *
         * (info->wLength - sizeof(VS_FIXEDFILEINFO)) * 4
         *
         * This extra buffer is used for ANSI to Unicode conversions in W-Calls.
         * info->wLength should be the same as len. Currently it isn't but that
         * doesn't seem to be a problem (len is bigger than info->wLength).
         */
        SetLastError(0);
        return (len - sizeof(VS_FIXEDFILEINFO)) * 4;

    case IMAGE_NT_SIGNATURE:
        /* We have a 32bit resource.
         *
         * XP/W2K/W2K3 uses a buffer which is 2 times the actual needed space + 4 bytes "FE2X"
         * This extra buffer is used for Unicode to ANSI conversions in A-Calls
         */
        SetLastError(0);
        return (len * 2) + 4;

    default:
        if (GetVersion() & 0x80000000) /* Windows 95/98 */
            SetLastError(ERROR_FILE_NOT_FOUND);
        else
            SetLastError(ERROR_RESOURCE_DATA_NOT_FOUND);
        return 0;
    }
}

/******************************************************************************
 *           GetFileVersionInfoSizeExA       (kernelbase.@)
 */
DWORD WINAPI GetFileVersionInfoSizeExA( DWORD flags, LPCSTR filename, LPDWORD handle )
{
    UNICODE_STRING filenameW;
    DWORD retval;

    TRACE("(0x%lx,%s,%p)\n", flags, debugstr_a(filename), handle );

    if(filename)
        RtlCreateUnicodeStringFromAsciiz(&filenameW, filename);
    else
        filenameW.Buffer = NULL;

    retval = GetFileVersionInfoSizeExW(flags, filenameW.Buffer, handle);

    RtlFreeUnicodeString(&filenameW);

    return retval;
}

/***********************************************************************
 *           GetFileVersionInfoExW           (kernelbase.@)
 */
BOOL WINAPI GetFileVersionInfoExW( DWORD flags, LPCWSTR filename, DWORD ignored, DWORD datasize, LPVOID data )
{
    static const char signature[4] = "FE2X";
    DWORD len, offset, magic = 1;
    HMODULE hModule;
    VS_VERSION_INFO_STRUCT32* vvis = data;

    TRACE("(0x%lx,%s,%ld,size=%ld,data=%p)\n",
          flags, debugstr_w(filename), ignored, datasize, data );

    if (!data)
    {
        SetLastError(ERROR_INVALID_DATA);
        return FALSE;
    }
    if (flags & ~FILE_VER_GET_LOCALISED)
        FIXME("flags 0x%lx ignored\n", flags & ~FILE_VER_GET_LOCALISED);

    if ((hModule = LoadLibraryExW( filename, 0, LOAD_LIBRARY_AS_IMAGE_RESOURCE )))
    {
        HRSRC hRsrc = NULL;
        if (!(flags & FILE_VER_GET_LOCALISED))
        {
            LANGID english = MAKELANGID( LANG_ENGLISH, SUBLANG_DEFAULT );
            hRsrc = FindResourceExW( hModule, (LPWSTR)VS_FILE_INFO,
                                     MAKEINTRESOURCEW(VS_VERSION_INFO), english );
        }
        if (!hRsrc)
            hRsrc = FindResourceW( hModule, MAKEINTRESOURCEW(VS_VERSION_INFO),
                                   (LPWSTR)VS_FILE_INFO );
        if (hRsrc)
        {
            HGLOBAL hMem = LoadResource( hModule, hRsrc );
            magic = IMAGE_NT_SIGNATURE;
            len = min( SizeofResource(hModule, hRsrc), datasize );
            memcpy( data, LockResource( hMem ), len );
            FreeResource( hMem );
        }
        FreeLibrary( hModule );
    }
    else
    {
        HANDLE handle = CreateFileW( filename, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                     NULL, OPEN_EXISTING, 0, 0 );
        if (handle == INVALID_HANDLE_VALUE) return 0;
        if ((magic = find_version_resource( handle, &len, &offset, flags )))
            len = read_data( handle, offset, data, min( len, datasize ));
        CloseHandle( handle );
    }

    switch (magic)
    {
    case IMAGE_OS2_SIGNATURE:
        /* We have a 16bit resource. */
        if (TRACE_ON(ver))
            print_vffi_debug( (VS_FIXEDFILEINFO *)VersionInfo16_Value( (VS_VERSION_INFO_STRUCT16 *)data ));
        SetLastError(0);
        return TRUE;

    case IMAGE_NT_SIGNATURE:
        /* We have a 32bit resource.
         *
         * XP/W2K/W2K3 uses a buffer which is 2 times the actual needed space + 4 bytes "FE2X"
         * This extra buffer is used for Unicode to ANSI conversions in A-Calls
         */
        len = vvis->wLength + sizeof(signature);
        if (datasize >= len) memcpy( (char*)data + vvis->wLength, signature, sizeof(signature) );
        if (TRACE_ON(ver))
            print_vffi_debug( (VS_FIXEDFILEINFO *)VersionInfo32_Value( vvis ));
        SetLastError(0);
        return TRUE;

    default:
        SetLastError( ERROR_RESOURCE_DATA_NOT_FOUND );
        return FALSE;
    }
}

/***********************************************************************
 *           GetFileVersionInfoExA           (kernelbase.@)
 */
BOOL WINAPI GetFileVersionInfoExA( DWORD flags, LPCSTR filename, DWORD handle, DWORD datasize, LPVOID data )
{
    UNICODE_STRING filenameW;
    BOOL retval;

    TRACE("(0x%lx,%s,%ld,size=%ld,data=%p)\n",
          flags, debugstr_a(filename), handle, datasize, data );

    if(filename)
        RtlCreateUnicodeStringFromAsciiz(&filenameW, filename);
    else
        filenameW.Buffer = NULL;

    retval = GetFileVersionInfoExW(flags, filenameW.Buffer, handle, datasize, data);

    RtlFreeUnicodeString(&filenameW);

    return retval;
}

/***********************************************************************
 *           GetFileVersionInfoW             (kernelbase.@)
 */
BOOL WINAPI GetFileVersionInfoW( LPCWSTR filename, DWORD handle, DWORD datasize, LPVOID data )
{
    return GetFileVersionInfoExW(FILE_VER_GET_LOCALISED, filename, handle, datasize, data);
}

/***********************************************************************
 *           GetFileVersionInfoA             (kernelbase.@)
 */
BOOL WINAPI GetFileVersionInfoA( LPCSTR filename, DWORD handle, DWORD datasize, LPVOID data )
{
    return GetFileVersionInfoExA(FILE_VER_GET_LOCALISED, filename, handle, datasize, data);
}

/***********************************************************************
 *           VersionInfo16_FindChild             [internal]
 */
static const VS_VERSION_INFO_STRUCT16 *VersionInfo16_FindChild( const VS_VERSION_INFO_STRUCT16 *info,
                                                                LPCSTR key, UINT len )
{
    const VS_VERSION_INFO_STRUCT16 *child = VersionInfo16_Children( info );

    while ((char *)child < (char *)info + info->wLength )
    {
        if (!strnicmp( child->szKey, key, len ) && !child->szKey[len])
            return child;

        if (!(child->wLength)) return NULL;
        child = VersionInfo16_Next( child );
    }

    return NULL;
}

/***********************************************************************
 *           VersionInfo32_FindChild             [internal]
 */
static const VS_VERSION_INFO_STRUCT32 *VersionInfo32_FindChild( const VS_VERSION_INFO_STRUCT32 *info,
                                                                LPCWSTR key, UINT len )
{
    const VS_VERSION_INFO_STRUCT32 *child = VersionInfo32_Children( info );

    while ((char *)child < (char *)info + info->wLength )
    {
        if (!wcsnicmp( child->szKey, key, len ) && !child->szKey[len])
            return child;

        if (!(child->wLength)) return NULL;
        child = VersionInfo32_Next( child );
    }

    return NULL;
}

/***********************************************************************
 *           VersionInfo16_QueryValue              [internal]
 *
 *    Gets a value from a 16-bit NE resource
 */
static BOOL VersionInfo16_QueryValue( const VS_VERSION_INFO_STRUCT16 *info, LPCSTR lpSubBlock,
                               LPVOID *lplpBuffer, UINT *puLen )
{
    while ( *lpSubBlock )
    {
        /* Find next path component */
        LPCSTR lpNextSlash;
        for ( lpNextSlash = lpSubBlock; *lpNextSlash; lpNextSlash++ )
            if ( *lpNextSlash == '\\' )
                break;

        /* Skip empty components */
        if ( lpNextSlash == lpSubBlock )
        {
            lpSubBlock++;
            continue;
        }

        /* We have a non-empty component: search info for key */
        info = VersionInfo16_FindChild( info, lpSubBlock, lpNextSlash-lpSubBlock );
        if ( !info )
        {
            if (puLen) *puLen = 0 ;
            SetLastError( ERROR_RESOURCE_TYPE_NOT_FOUND );
            return FALSE;
        }

        /* Skip path component */
        lpSubBlock = lpNextSlash;
    }

    /* Return value */
    *lplpBuffer = VersionInfo16_Value( info );
    if (puLen)
        *puLen = info->wValueLength;

    return TRUE;
}

/***********************************************************************
 *           VersionInfo32_QueryValue              [internal]
 *
 *    Gets a value from a 32-bit PE resource
 */
static BOOL VersionInfo32_QueryValue( const VS_VERSION_INFO_STRUCT32 *info, LPCWSTR lpSubBlock,
                                      LPVOID *lplpBuffer, UINT *puLen, BOOL *pbText )
{
    PVOID ptr;
    TRACE("lpSubBlock : (%s)\n", debugstr_w(lpSubBlock));

    while ( *lpSubBlock )
    {
        /* Find next path component */
        LPCWSTR lpNextSlash;
        for ( lpNextSlash = lpSubBlock; *lpNextSlash; lpNextSlash++ )
            if ( *lpNextSlash == '\\' )
                break;

        /* Skip empty components */
        if ( lpNextSlash == lpSubBlock )
        {
            lpSubBlock++;
            continue;
        }

        /* We have a non-empty component: search info for key */
        info = VersionInfo32_FindChild( info, lpSubBlock, lpNextSlash-lpSubBlock );
        if ( !info )
        {
            if (puLen) *puLen = 0 ;
            SetLastError( ERROR_RESOURCE_TYPE_NOT_FOUND );
            return FALSE;
        }

        /* Skip path component */
        lpSubBlock = lpNextSlash;
    }

    /* Return value */
    ptr = VersionInfo32_Value(info);
    if ((PBYTE)ptr >= ((PBYTE)info + info->wLength))  /* empty value */
        ptr = (WCHAR*)info->szKey + wcslen(info->szKey);

    *lplpBuffer = ptr;
    if (puLen)
        *puLen = info->wValueLength;
    if (pbText)
        *pbText = info->wType;

    return TRUE;
}

/***********************************************************************
 *           VerQueryValueA              (kernelbase.@)
 */
BOOL WINAPI VerQueryValueA( LPCVOID pBlock, LPCSTR lpSubBlock,
                               LPVOID *lplpBuffer, PUINT puLen )
{
    static const char rootA[] = "\\";
    const VS_VERSION_INFO_STRUCT16 *info = pBlock;

    TRACE("(%p,%s,%p,%p)\n",
                pBlock, debugstr_a(lpSubBlock), lplpBuffer, puLen );

     if (!pBlock)
        return FALSE;

    if (lpSubBlock == NULL || lpSubBlock[0] == '\0')
        lpSubBlock = rootA;

    if ( !VersionInfoIs16( info ) )
    {
        BOOL ret, isText;
        INT len;
        LPWSTR lpSubBlockW;
        UINT value_len;

        len  = MultiByteToWideChar(CP_ACP, 0, lpSubBlock, -1, NULL, 0);
        lpSubBlockW = HeapAlloc(GetProcessHeap(), 0, len * sizeof(WCHAR));

        if (!lpSubBlockW)
            return FALSE;

        MultiByteToWideChar(CP_ACP, 0, lpSubBlock, -1, lpSubBlockW, len);

        ret = VersionInfo32_QueryValue(pBlock, lpSubBlockW, lplpBuffer, &value_len, &isText);
        if (puLen) *puLen = value_len;

        HeapFree(GetProcessHeap(), 0, lpSubBlockW);

        if (ret && isText)
        {
            /* Set lpBuffer so it points to the 'empty' area where we store
             * the converted strings
             */
            LPSTR lpBufferA = (LPSTR)pBlock + info->wLength + 4;
            DWORD pos = (LPCSTR)*lplpBuffer - (LPCSTR)pBlock;
            len = WideCharToMultiByte(CP_ACP, 0, *lplpBuffer, value_len,
                                      lpBufferA + pos, info->wLength - pos, NULL, NULL);
            *lplpBuffer = lpBufferA + pos;
            if (puLen) *puLen = len;
        }
        return ret;
    }

    return VersionInfo16_QueryValue(info, lpSubBlock, lplpBuffer, puLen);
}

/***********************************************************************
 *           VerQueryValueW              (kernelbase.@)
 */
BOOL WINAPI VerQueryValueW( LPCVOID pBlock, LPCWSTR lpSubBlock,
                               LPVOID *lplpBuffer, PUINT puLen )
{
    const VS_VERSION_INFO_STRUCT32 *info = pBlock;

    TRACE("(%p,%s,%p,%p)\n",
                pBlock, debugstr_w(lpSubBlock), lplpBuffer, puLen );

    if (!pBlock)
        return FALSE;

    if (!lpSubBlock || !lpSubBlock[0])
        lpSubBlock = L"\\";

    if ( VersionInfoIs16( info ) )
    {
        BOOL ret;
        int len;
        LPSTR lpSubBlockA;

        len = WideCharToMultiByte(CP_ACP, 0, lpSubBlock, -1, NULL, 0, NULL, NULL);
        lpSubBlockA = HeapAlloc(GetProcessHeap(), 0, len * sizeof(char));

        if (!lpSubBlockA)
            return FALSE;

        WideCharToMultiByte(CP_ACP, 0, lpSubBlock, -1, lpSubBlockA, len, NULL, NULL);

        ret = VersionInfo16_QueryValue(pBlock, lpSubBlockA, lplpBuffer, puLen);

        HeapFree(GetProcessHeap(), 0, lpSubBlockA);

        if (ret && wcscmp( lpSubBlock, L"\\" ) && wcsicmp( lpSubBlock, L"\\VarFileInfo\\Translation" ))
        {
            /* Set lpBuffer so it points to the 'empty' area where we store
             * the converted strings
             */
            LPWSTR lpBufferW = (LPWSTR)((LPSTR)pBlock + info->wLength);
            DWORD pos = (LPCSTR)*lplpBuffer - (LPCSTR)pBlock;
            DWORD max = (info->wLength - sizeof(VS_FIXEDFILEINFO)) * 4 - info->wLength;

            len = MultiByteToWideChar(CP_ACP, 0, *lplpBuffer, -1,
                                      lpBufferW + pos, max/sizeof(WCHAR) - pos );
            *lplpBuffer = lpBufferW + pos;
            if (puLen) *puLen = len;
        }
        return ret;
    }

    return VersionInfo32_QueryValue(info, lpSubBlock, lplpBuffer, puLen, NULL);
}


/******************************************************************************
 *   file_existsA
 */
static BOOL file_existsA( char const * path, char const * file, BOOL excl )
{
    DWORD sharing = excl ? 0 : FILE_SHARE_READ | FILE_SHARE_WRITE;
    char filename[MAX_PATH];
    int len;
    HANDLE handle;

    if (path)
    {
        strcpy( filename, path );
        len = strlen(filename);
        if (len && filename[len - 1] != '\\') strcat( filename, "\\" );
        strcat( filename, file );
    }
    else if (!SearchPathA( NULL, file, NULL, MAX_PATH, filename, NULL )) return FALSE;

    handle = CreateFileA( filename, 0, sharing, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, 0 );
    if (handle == INVALID_HANDLE_VALUE) return FALSE;
    CloseHandle( handle );
    return TRUE;
}

/******************************************************************************
 *   file_existsW
 */
static BOOL file_existsW( const WCHAR *path, const WCHAR *file, BOOL excl )
{
    DWORD sharing = excl ? 0 : FILE_SHARE_READ | FILE_SHARE_WRITE;
    WCHAR filename[MAX_PATH];
    int len;
    HANDLE handle;

    if (path)
    {
        lstrcpyW( filename, path );
        len = lstrlenW(filename);
        if (len && filename[len - 1] != '\\') lstrcatW( filename, L"\\" );
        lstrcatW( filename, file );
    }
    else if (!SearchPathW( NULL, file, NULL, MAX_PATH, filename, NULL )) return FALSE;

    handle = CreateFileW( filename, 0, sharing, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, 0 );
    if (handle == INVALID_HANDLE_VALUE) return FALSE;
    CloseHandle( handle );
    return TRUE;
}

/*****************************************************************************
 *   VerFindFileA (kernelbase.@)
 *
 *   Determines where to install a file based on whether it locates another
 *   version of the file in the system.  The values VerFindFile returns are
 *   used in a subsequent call to the VerInstallFile function.
 */
DWORD WINAPI VerFindFileA( DWORD flags, LPCSTR filename, LPCSTR win_dir, LPCSTR app_dir,
                           LPSTR cur_dir, PUINT curdir_len, LPSTR dest, PUINT dest_len )
{
    DWORD  retval = 0;
    const char *curDir;
    const char *destDir;
    char winDir[MAX_PATH], systemDir[MAX_PATH];

    TRACE("flags = %lx filename=%s windir=%s appdir=%s curdirlen=%p(%u) destdirlen=%p(%u)\n",
          flags, debugstr_a(filename), debugstr_a(win_dir), debugstr_a(app_dir),
          curdir_len, curdir_len ? *curdir_len : 0, dest_len, dest_len ? *dest_len : 0 );

    /* Figure out where the file should go; shared files default to the
       system directory */

    GetSystemDirectoryA(systemDir, sizeof(systemDir));
    curDir = "";

    if(flags & VFFF_ISSHAREDFILE)
    {
        destDir = systemDir;
        /* Were we given a filename?  If so, try to find the file. */
        if(filename)
        {
            if(file_existsA(destDir, filename, FALSE)) curDir = destDir;
            else if(app_dir && file_existsA(app_dir, filename, FALSE))
                curDir = app_dir;

            if(!file_existsA(systemDir, filename, FALSE))
                retval |= VFF_CURNEDEST;
        }
    }
    else /* not a shared file */
    {
        destDir = app_dir ? app_dir : "";
        if(filename)
        {
            GetWindowsDirectoryA( winDir, MAX_PATH );
            if(file_existsA(destDir, filename, FALSE)) curDir = destDir;
            else if(file_existsA(winDir, filename, FALSE))
                curDir = winDir;
            else if(file_existsA(systemDir, filename, FALSE))
                curDir = systemDir;

            if (app_dir && app_dir[0])
            {
                if(!file_existsA(app_dir, filename, FALSE))
                    retval |= VFF_CURNEDEST;
            }
            else if(file_existsA(NULL, filename, FALSE))
                retval |= VFF_CURNEDEST;
        }
    }

    /* Check to see if the file exists and is in use by another application */
    if (filename && file_existsA(curDir, filename, FALSE))
    {
        if (filename && !file_existsA(curDir, filename, TRUE))
           retval |= VFF_FILEINUSE;
    }

    if (dest_len && dest)
    {
        UINT len = strlen(destDir) + 1;
        if (*dest_len < len) retval |= VFF_BUFFTOOSMALL;
        lstrcpynA(dest, destDir, *dest_len);
        *dest_len = len;
    }
    if (curdir_len && cur_dir)
    {
        UINT len = strlen(curDir) + 1;
        if (*curdir_len < len) retval |= VFF_BUFFTOOSMALL;
        lstrcpynA(cur_dir, curDir, *curdir_len);
        *curdir_len = len;
    }

    TRACE("ret = %lu (%s%s%s) curdir=%s destdir=%s\n", retval,
          (retval & VFF_CURNEDEST) ? "VFF_CURNEDEST " : "",
          (retval & VFF_FILEINUSE) ? "VFF_FILEINUSE " : "",
          (retval & VFF_BUFFTOOSMALL) ? "VFF_BUFFTOOSMALL " : "",
          debugstr_a(cur_dir), debugstr_a(dest));

    return retval;
}

/*****************************************************************************
 * VerFindFileW (kernelbase.@)
 */
DWORD WINAPI VerFindFileW( DWORD flags, LPCWSTR filename, LPCWSTR win_dir, LPCWSTR app_dir,
                           LPWSTR cur_dir, PUINT curdir_len, LPWSTR dest, PUINT dest_len )
{
    DWORD retval = 0;
    const WCHAR *curDir;
    const WCHAR *destDir;

    TRACE("flags = %lx filename=%s windir=%s appdir=%s curdirlen=%p(%u) destdirlen=%p(%u)\n",
          flags, debugstr_w(filename), debugstr_w(win_dir), debugstr_w(app_dir),
          curdir_len, curdir_len ? *curdir_len : 0, dest_len, dest_len ? *dest_len : 0 );

    /* Figure out where the file should go; shared files default to the
       system directory */

    curDir = L"";

    if(flags & VFFF_ISSHAREDFILE)
    {
        destDir = system_dir;
        /* Were we given a filename?  If so, try to find the file. */
        if(filename)
        {
            if(file_existsW(destDir, filename, FALSE)) curDir = destDir;
            else if(app_dir && file_existsW(app_dir, filename, FALSE))
            {
                curDir = app_dir;
                retval |= VFF_CURNEDEST;
            }
        }
    }
    else /* not a shared file */
    {
        destDir = app_dir ? app_dir : L"";
        if(filename)
        {
            if(file_existsW(destDir, filename, FALSE)) curDir = destDir;
            else if(file_existsW(windows_dir, filename, FALSE))
            {
                curDir = windows_dir;
                retval |= VFF_CURNEDEST;
            }
            else if (file_existsW(system_dir, filename, FALSE))
            {
                curDir = system_dir;
                retval |= VFF_CURNEDEST;
            }
        }
    }

    if (filename && !file_existsW(curDir, filename, TRUE))
        retval |= VFF_FILEINUSE;

    if (dest_len && dest)
    {
        UINT len = lstrlenW(destDir) + 1;
        if (*dest_len < len) retval |= VFF_BUFFTOOSMALL;
        lstrcpynW(dest, destDir, *dest_len);
        *dest_len = len;
    }
    if (curdir_len && cur_dir)
    {
        UINT len = lstrlenW(curDir) + 1;
        if (*curdir_len < len) retval |= VFF_BUFFTOOSMALL;
        lstrcpynW(cur_dir, curDir, *curdir_len);
        *curdir_len = len;
    }

    TRACE("ret = %lu (%s%s%s) curdir=%s destdir=%s\n", retval,
          (retval & VFF_CURNEDEST) ? "VFF_CURNEDEST " : "",
          (retval & VFF_FILEINUSE) ? "VFF_FILEINUSE " : "",
          (retval & VFF_BUFFTOOSMALL) ? "VFF_BUFFTOOSMALL " : "",
          debugstr_w(cur_dir), debugstr_w(dest));
    return retval;
}


/***********************************************************************
 *         GetProductInfo   (kernelbase.@)
 */
BOOL WINAPI DECLSPEC_HOTPATCH GetProductInfo( DWORD os_major, DWORD os_minor,
                                              DWORD sp_major, DWORD sp_minor, DWORD *type )
{
    return RtlGetProductInfo( os_major, os_minor, sp_major, sp_minor, type );
}


/***********************************************************************
 *         GetVersion   (kernelbase.@)
 */
DWORD WINAPI GetVersion(void)
{
    OSVERSIONINFOEXW info;
    DWORD result;

    info.dwOSVersionInfoSize = sizeof(info);
    if (!GetVersionExW( (OSVERSIONINFOW *)&info )) return 0;

    result = MAKELONG( MAKEWORD( info.dwMajorVersion, info.dwMinorVersion ),
                       (info.dwPlatformId ^ 2) << 14 );

    if (info.dwPlatformId == VER_PLATFORM_WIN32_NT)
        result |= LOWORD(info.dwBuildNumber) << 16;
    return result;
}


/***********************************************************************
 *         GetVersionExA   (kernelbase.@)
 */
BOOL WINAPI GetVersionExA( OSVERSIONINFOA *info )
{
    OSVERSIONINFOEXW infoW;

    if (info->dwOSVersionInfoSize != sizeof(OSVERSIONINFOA) &&
        info->dwOSVersionInfoSize != sizeof(OSVERSIONINFOEXA))
    {
        WARN( "wrong OSVERSIONINFO size from app (got: %ld)\n", info->dwOSVersionInfoSize );
        SetLastError( ERROR_INSUFFICIENT_BUFFER );
        return FALSE;
    }

    infoW.dwOSVersionInfoSize = sizeof(infoW);
    if (!GetVersionExW( (OSVERSIONINFOW *)&infoW )) return FALSE;

    info->dwMajorVersion = infoW.dwMajorVersion;
    info->dwMinorVersion = infoW.dwMinorVersion;
    info->dwBuildNumber  = infoW.dwBuildNumber;
    info->dwPlatformId   = infoW.dwPlatformId;
    WideCharToMultiByte( CP_ACP, 0, infoW.szCSDVersion, -1,
                         info->szCSDVersion, sizeof(info->szCSDVersion), NULL, NULL );

    if (info->dwOSVersionInfoSize == sizeof(OSVERSIONINFOEXA))
    {
        OSVERSIONINFOEXA *vex = (OSVERSIONINFOEXA *)info;
        vex->wServicePackMajor = infoW.wServicePackMajor;
        vex->wServicePackMinor = infoW.wServicePackMinor;
        vex->wSuiteMask        = infoW.wSuiteMask;
        vex->wProductType      = infoW.wProductType;
    }
    return TRUE;
}


/***********************************************************************
 *         GetVersionExW   (kernelbase.@)
 */
BOOL WINAPI GetVersionExW( OSVERSIONINFOW *info )
{
    static INIT_ONCE init_once = INIT_ONCE_STATIC_INIT;

    if (info->dwOSVersionInfoSize != sizeof(OSVERSIONINFOW) &&
        info->dwOSVersionInfoSize != sizeof(OSVERSIONINFOEXW))
    {
        WARN( "wrong OSVERSIONINFO size from app (got: %ld)\n", info->dwOSVersionInfoSize );
        return FALSE;
    }

    if (!InitOnceExecuteOnce(&init_once, init_current_version, NULL, NULL)) return FALSE;

    info->dwMajorVersion = current_version.dwMajorVersion;
    info->dwMinorVersion = current_version.dwMinorVersion;
    info->dwBuildNumber  = current_version.dwBuildNumber;
    info->dwPlatformId   = current_version.dwPlatformId;
    wcscpy( info->szCSDVersion, current_version.szCSDVersion );

    if (info->dwOSVersionInfoSize == sizeof(OSVERSIONINFOEXW))
    {
        OSVERSIONINFOEXW *vex = (OSVERSIONINFOEXW *)info;
        vex->wServicePackMajor = current_version.wServicePackMajor;
        vex->wServicePackMinor = current_version.wServicePackMinor;
        vex->wSuiteMask        = current_version.wSuiteMask;
        vex->wProductType      = current_version.wProductType;
    }
    return TRUE;
}

/***********************************************************************
 * MyOS: programs in packages (.msix, .appx).
 *
 * WINGET.EXE (userland/winget/wg_msix.c) unpacks a package to C:\Program Files\WindowsApps\<full name> and enters it for
 * the account below the key "repository".  A process belongs to the package its program file lies in.  What the
 * functions answer was compared with Windows 11 (build/apptest/apps/pkgid.c), for a program without a package and for
 * one with the identity of Windows' Notepad.
 */
#define PACKAGE_NAME_MAX  50
#define PACKAGE_RES_MAX   30
#define PACKAGE_PUBID_LEN 13
#define PACKAGE_FULL_MAX  127
#define PACKAGE_FAM_MAX   64

struct package_name
{
    WCHAR name[PACKAGE_NAME_MAX + 1], resource[PACKAGE_RES_MAX + 1], pubid[PACKAGE_PUBID_LEN + 1];
    PACKAGE_VERSION version;
    UINT32 arch;
};

#include <pshpack4.h>
typedef struct
{
    UINT32 reserved, flags;
    WCHAR *path, *full, *family;
    PACKAGE_ID id;
} MYOS_PACKAGE_INFO;
#include <poppack.h>

/* MyOS (0272): "X:\\Program Files\\WindowsApps\\" or "X:\\WindowsApps\\": the apps of a Windows on another partition are used where they lie.
 * Returns the length up to the package's folder, 0 = no such place; which package it is says the entry with this folder (package_installed) */
static UINT32 packages_dir_len( const WCHAR *image )
{
    static const WCHAR dirs[][30] = { L":\\Program Files\\WindowsApps\\", L":\\WindowsApps\\" };
    UINT32 i;

    if (!image[0]) return 0;
    for (i = 0; i < ARRAY_SIZE(dirs); i++)
        if (!wcsnicmp( image + 1, dirs[i], lstrlenW( dirs[i] ) )) return 1 + lstrlenW( dirs[i] );
    return 0;
}
static const WCHAR repository[] = L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\Repository\\Packages";

static const struct
{
    UINT32 code;
    const WCHAR *name;
}
arch_names[] =
{
    {PROCESSOR_ARCHITECTURE_INTEL,         L"x86"},
    {PROCESSOR_ARCHITECTURE_ARM,           L"arm"},
    {PROCESSOR_ARCHITECTURE_AMD64,         L"x64"},
    {PROCESSOR_ARCHITECTURE_NEUTRAL,       L"neutral"},
    {PROCESSOR_ARCHITECTURE_ARM64,         L"arm64"},
    {PROCESSOR_ARCHITECTURE_UNKNOWN,       L"unknown"},
};

/* a string for the caller: its length with the NUL comes back in any case */
static LONG give_string( const WCHAR *str, UINT32 *len, WCHAR *buffer )
{
    UINT32 room, need = lstrlenW( str ) + 1;

    room = *len;
    *len = need;
    if (room < need) return ERROR_INSUFFICIENT_BUFFER;
    memcpy( buffer, str, need * sizeof(WCHAR) );
    return ERROR_SUCCESS;
}

static BOOL name_part_ok( const WCHAR *s, UINT32 len, UINT32 min, UINT32 max )
{
    UINT32 i;

    if (len < min || len > max) return FALSE;
    for (i = 0; i < len; i++)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') || s[i] == '.' || s[i] == '-')) return FALSE;
    return TRUE;
}
static BOOL pubid_ok( const WCHAR *s, UINT32 len )
{
    UINT32 i;

    if (len != PACKAGE_PUBID_LEN) return FALSE;
    for (i = 0; i < len; i++)
    {
        WCHAR c = s[i] | 0x20;
        if (!((s[i] >= '0' && s[i] <= '9') || (c >= 'a' && c <= 'z' && c != 'i' && c != 'l' && c != 'o' && c != 'u'))) return FALSE;
    }
    return TRUE;
}

/* "Name_1.2.3.4_x64_resource_publisher" */
static BOOL parse_full_name( const WCHAR *full, struct package_name *p )
{
    const WCHAR *part[5];
    UINT32 len[5], i, v;
    USHORT ver[4];

    if (!full) return FALSE;
    for (i = 0; i < 5; i++)
    {
        part[i] = full;
        while (*full && *full != '_') full++;
        len[i] = full - part[i];
        if (i < 4 && !*full++) return FALSE;
    }
    if (*full) return FALSE;
    if (!name_part_ok( part[0], len[0], 3, PACKAGE_NAME_MAX ) || !pubid_ok( part[4], len[4] )) return FALSE;
    if (!(len[3] == 1 && part[3][0] == '~') && !name_part_ok( part[3], len[3], 0, PACKAGE_RES_MAX )) return FALSE;
    memset( p, 0, sizeof(*p) );
    for (i = 0; i < ARRAY_SIZE(arch_names); i++)
        if (lstrlenW( arch_names[i].name ) == len[2] && !wcsnicmp( part[2], arch_names[i].name, len[2] )) break;
    if (i == ARRAY_SIZE(arch_names) || arch_names[i].code == PROCESSOR_ARCHITECTURE_UNKNOWN) return FALSE;
    p->arch = arch_names[i].code;
    for (i = 0, full = part[1]; i < 4; i++)
    {
        if (*full < '0' || *full > '9') return FALSE;
        for (v = 0; *full >= '0' && *full <= '9'; full++) if ((v = v * 10 + *full - '0') > 0xffff) return FALSE;
        ver[i] = v;
        if (i < 3 ? *full++ != '.' : full != part[1] + len[1]) return FALSE;
    }
    p->version.Major = ver[0];
    p->version.Minor = ver[1];
    p->version.Build = ver[2];
    p->version.Revision = ver[3];
    memcpy( p->name, part[0], len[0] * sizeof(WCHAR) );
    memcpy( p->resource, part[3], len[3] * sizeof(WCHAR) );
    memcpy( p->pubid, part[4], len[4] * sizeof(WCHAR) );
    return TRUE;
}
/* "Name_publisher" */
static BOOL parse_family( const WCHAR *family, UINT32 len, UINT32 *name_len )
{
    UINT32 n = 0;

    while (n < len && family[n] != '_') n++;
    *name_len = n;
    return n < len && name_part_ok( family, n, 3, PACKAGE_NAME_MAX ) && pubid_ok( family + n + 1, len - n - 1 );
}
static BOOL app_id_ok( const WCHAR *s, UINT32 len )
{
    return name_part_ok( s, len, 1, 64 );
}
/* the publisher's short name: the first 64 bits of the SHA-256 of the name, five bits a letter */
static BOOL publisher_id( const WCHAR *publisher, WCHAR id[PACKAGE_PUBID_LEN + 1] )
{
    static const WCHAR letters[] = L"0123456789abcdefghjkmnpqrstvwxyz";
    static const UINT32 k[64] =
    {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
        0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
        0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
        0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
        0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
        0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
    };
    UINT32 h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 }, w[64], s[8], t1, t2;
    UINT32 bytes = lstrlenW( publisher ) * sizeof(WCHAR), blocks = (bytes + 9 + 63) / 64, b, i;
    BYTE sum[9];

    if (!bytes || bytes > 16384) return FALSE;
#define ROR(x,n) ((x) >> (n) | (x) << (32 - (n)))
    for (b = 0; b < blocks; b++)
    {
        for (i = 0; i < 64; i++)
        {
            UINT32 at = b * 64 + i, c = at < bytes ? ((const BYTE *)publisher)[at] : at == bytes ? 0x80 : 0;
            if (!(i & 3)) w[i / 4] = 0;
            w[i / 4] |= c << (24 - (i & 3) * 8);
        }
        if (b == blocks - 1) w[15] = bytes * 8;
        for (i = 16; i < 64; i++)
            w[i] = w[i - 16] + w[i - 7] + (ROR( w[i - 15], 7 ) ^ ROR( w[i - 15], 18 ) ^ w[i - 15] >> 3) + (ROR( w[i - 2], 17 ) ^ ROR( w[i - 2], 19 ) ^ w[i - 2] >> 10);
        memcpy( s, h, sizeof(s) );
        for (i = 0; i < 64; i++)
        {
            t1 = s[7] + (ROR( s[4], 6 ) ^ ROR( s[4], 11 ) ^ ROR( s[4], 25 )) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + k[i] + w[i];
            t2 = (ROR( s[0], 2 ) ^ ROR( s[0], 13 ) ^ ROR( s[0], 22 )) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
            memmove( s + 1, s, 7 * sizeof(*s) );
            s[4] += t1;
            s[0] = t1 + t2;
        }
        for (i = 0; i < 8; i++) h[i] += s[i];
    }
#undef ROR
    for (i = 0; i < 8; i++) sum[i] = h[i / 4] >> (24 - (i & 3) * 8);
    sum[8] = 0;                                     /* 64 bits and a zero make 13 letters */
    for (i = 0; i < PACKAGE_PUBID_LEN; i++) id[i] = letters[(sum[i * 5 / 8] << 8 | sum[i * 5 / 8 + 1]) >> (11 - i * 5 % 8) & 31];
    id[i] = 0;
    return TRUE;
}

/* a value of an installed package (sub: one of its programs), allocated; NULL = there is none */
static WCHAR *package_value( const WCHAR *full, const WCHAR *sub, const WCHAR *value )
{
    WCHAR key[ARRAY_SIZE(repository) + 2 * PACKAGE_FULL_MAX + 4], *ret = NULL;
    DWORD size = 0;

    if (lstrlenW( full ) > PACKAGE_FULL_MAX || (sub && lstrlenW( sub ) > PACKAGE_FULL_MAX)) return NULL;
    swprintf( key, ARRAY_SIZE(key), sub ? L"%s\\%s\\%s" : L"%s\\%s", repository, full, sub );
    if (RegGetValueW( HKEY_CURRENT_USER, key, value, RRF_RT_REG_SZ, NULL, NULL, &size )) return NULL;
    if (!(ret = HeapAlloc( GetProcessHeap(), 0, size + sizeof(WCHAR) ))) return NULL;
    if (!RegGetValueW( HKEY_CURRENT_USER, key, value, RRF_RT_REG_SZ, NULL, ret, &size )) return ret;
    HeapFree( GetProcessHeap(), 0, ret );
    return NULL;
}
static BOOL package_installed( const WCHAR *full )
{
    WCHAR *root = package_value( full, NULL, L"PackageRootFolder" );

    if (!root) return FALSE;
    HeapFree( GetProcessHeap(), 0, root );
    return TRUE;
}

/* (0272) is this the folder the package is entered with, and not one of the same name on another drive? */
static BOOL package_is_at( const WCHAR *full, const WCHAR *image, UINT32 len )
{
    WCHAR *root = package_value( full, NULL, L"PackageRootFolder" );
    BOOL ret = root && lstrlenW( root ) == len && !wcsnicmp( root, image, len );

    HeapFree( GetProcessHeap(), 0, root );
    return ret;
}

/* the package that a process was started from; path: its program, from the package's folder on */
static BOOL package_of_process( HANDLE process, WCHAR full[PACKAGE_FULL_MAX + 1], WCHAR *path, DWORD path_len )
{
    static WCHAR own[PACKAGE_FULL_MAX + 1], own_path[MAX_PATH];
    static LONG own_known;                          /* 1 = in a package, 2 = not */
    UINT32 dir_len;
    BOOL self = process == GetCurrentProcess() || GetProcessId( process ) == GetCurrentProcessId();
    WCHAR image[1024];
    DWORD len = ARRAY_SIZE(image), i;
    struct package_name name;

    if (self && own_known)
    {
        if (own_known == 2) return FALSE;
        lstrcpyW( full, own );
        if (path) lstrcpynW( path, own_path, path_len );
        return TRUE;
    }
    full[0] = 0;
    if (QueryFullProcessImageNameW( process, 0, image, &len ) && (dir_len = packages_dir_len( image )))
    {
        for (i = 0; image[dir_len + i] && image[dir_len + i] != '\\' && i < PACKAGE_FULL_MAX; i++) full[i] = image[dir_len + i];
        full[i] = 0;
        if (image[dir_len + i] != '\\' || !parse_full_name( full, &name ) || !package_is_at( full, image, dir_len + i )) full[0] = 0;
        else if (path) lstrcpynW( path, image + dir_len + i + 1, path_len );
        if (self && full[0])
        {
            lstrcpynW( own_path, image + dir_len + i + 1, ARRAY_SIZE(own_path) );
            lstrcpyW( own, full );
        }
    }
    if (self) InterlockedExchange( &own_known, full[0] ? 1 : 2 );
    return full[0] != 0;
}
static void family_of( const WCHAR *full, WCHAR family[PACKAGE_FAM_MAX + 1] )
{
    struct package_name name;

    family[0] = 0;
    if (parse_full_name( full, &name )) swprintf( family, PACKAGE_FAM_MAX + 1, L"%s_%s", name.name, name.pubid );
}
/* the program's id in its package, by its file; a program the manifest does not name belongs to the first one */
static BOOL app_of_program( const WCHAR *full, const WCHAR *path, WCHAR *app, DWORD app_len )
{
    WCHAR *list = package_value( full, NULL, L"Applications" ), *p, *next, *exe;

    app[0] = 0;
    for (p = list; p && *p; p = next)
    {
        for (next = p; *next && *next != ';'; next++) ;
        if (*next) *next++ = 0;
        if (!app[0]) lstrcpynW( app, p, app_len );
        if (!path || !(exe = package_value( full, p, L"Executable" ))) continue;
        if (!wcsicmp( exe, path )) next = p + lstrlenW( p ) + 1, lstrcpynW( app, p, app_len ), path = NULL;
        HeapFree( GetProcessHeap(), 0, exe );
        if (!path) break;
    }
    HeapFree( GetProcessHeap(), 0, list );
    return app[0] != 0;
}

/* MyOS (0319): what kind of program this process is: 0 = not out of a package, 1 = a desktop program out of one, 2 = one of the Universal Windows Platform.  winget enters the
 * EntryPoint of those only; the other programs of such a package (its helpers for the desktop) are desktop programs. */
int kind_of_program(void)
{
    static LONG known;
    WCHAR full[PACKAGE_FULL_MAX + 1], path[MAX_PATH], app[100], *exe, *entry;
    int kind = 0;

    if (known) return known - 1;
    if (package_of_process( GetCurrentProcess(), full, path, ARRAY_SIZE(path) ))
    {
        kind = 1;
        if (app_of_program( full, path, app, ARRAY_SIZE(app) ) && (exe = package_value( full, app, L"Executable" )))
        {
            if (!wcsicmp( exe, path ) && (entry = package_value( full, app, L"EntryPoint" )))
            {
                if (*entry) kind = 2;
                HeapFree( GetProcessHeap(), 0, entry );
            }
            HeapFree( GetProcessHeap(), 0, exe );
        }
    }
    InterlockedExchange( &known, kind + 1 );
    return kind;
}

/* ids and what they point to, one behind the other: put() only counts when there is no room */
struct packer { BYTE *base; UINT32 room, used; };
static WCHAR *put_string( struct packer *p, const WCHAR *str )
{
    UINT32 size = (lstrlenW( str ) + 1) * sizeof(WCHAR);
    WCHAR *ret = (WCHAR *)(p->base + p->used);

    p->used += size;
    if (!p->base || p->used > p->room) return NULL;
    memcpy( ret, str, size );
    return ret;
}
/* basic: from the name alone, the resource is an empty string then and the publisher is missing */
static void put_id( struct packer *p, PACKAGE_ID *id, const struct package_name *name, const WCHAR *publisher, BOOL basic )
{
    PACKAGE_ID r;

    memset( &r, 0, sizeof(r) );
    r.processorArchitecture = name->arch;
    r.version = name->version;
    r.name = put_string( p, name->name );
    if (publisher) r.publisher = put_string( p, publisher );
    if (basic || name->resource[0]) r.resourceId = put_string( p, name->resource );
    r.publisherId = put_string( p, name->pubid );
    if (p->base && p->used <= p->room) *id = r;
}
static LONG give_id( const WCHAR *full, BOOL basic, UINT32 *len, BYTE *buffer )
{
    struct package_name name;
    struct packer p = { buffer, *len, sizeof(PACKAGE_ID) };
    WCHAR *publisher = NULL;

    if (!parse_full_name( full, &name )) return ERROR_INVALID_PARAMETER;
    if (!basic && !(publisher = package_value( full, NULL, L"Publisher" ))) return ERROR_NOT_FOUND;
    put_id( &p, (PACKAGE_ID *)buffer, &name, publisher, basic );
    HeapFree( GetProcessHeap(), 0, publisher );
    *len = p.used;
    return p.used > p.room ? ERROR_INSUFFICIENT_BUFFER : ERROR_SUCCESS;
}

/***********************************************************************
 * MyOS: frameworks that a program joins while it runs ("dynamic dependencies" of Windows 11).  WinUI 3 programs without a package find the
 * Windows App Runtime that way.  The answers are those of Windows 11 (26200), measured with build/apptest/apps/dyndep.c.
 */

struct dependency
{
    struct list entry;
    WCHAR id[40], family[PACKAGE_FAM_MAX + 1];
    WCHAR full[PACKAGE_FULL_MAX + 1];       /* what it stands for, as long as somebody uses it */
    PACKAGE_VERSION version;                /* at least this one */
    UINT32 archs, used;
    BOOL deleted;
};
struct joined                               /* PACKAGEDEPENDENCY_CONTEXT; in the order in which libraries and classes are looked for */
{
    struct list entry;
    struct dependency *dep;
    INT32 rank;
    BOOL first;                             /* goes before the program's own package when it has the same rank */
    BOOL libraries_first;                   /* MyOS (0337): what lies beneath the program: its libraries mean each other, but the program's classes are the program's */
};
static struct list dependencies = LIST_INIT( dependencies );
static struct list joined_list = LIST_INIT( joined_list );
static UINT32 joined_revision;
static CRITICAL_SECTION joined_section;
static CRITICAL_SECTION_DEBUG joined_section_debug =
{
    0, 0, &joined_section,
    { &joined_section_debug.ProcessLocksList, &joined_section_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": joined_section") }
};
static CRITICAL_SECTION joined_section = { &joined_section_debug, -1, 0, 0, 0, 0 };

static const WCHAR kept_dependencies[] = L"Software\\MyOS\\PackageDependencies";       /* those that live longer than the program */

static WCHAR *copy_string( const WCHAR *str )
{
    WCHAR *ret = HeapAlloc( GetProcessHeap(), 0, (lstrlenW( str ) + 1) * sizeof(WCHAR) );
    if (ret) lstrcpyW( ret, str );
    return ret;
}
static UINT32 arch_bit( UINT32 arch )
{
    switch (arch)
    {
    case PROCESSOR_ARCHITECTURE_NEUTRAL: return 0x01;
    case PROCESSOR_ARCHITECTURE_INTEL:   return 0x02;
    case PROCESSOR_ARCHITECTURE_AMD64:   return 0x04;
    case PROCESSOR_ARCHITECTURE_ARM:     return 0x08;
    case PROCESSOR_ARCHITECTURE_ARM64:   return 0x10;
    }
    return 0;
}
static UINT64 version_number( PACKAGE_VERSION v )
{
    return (UINT64)v.Major << 48 | (UINT64)v.Minor << 32 | (UINT32)v.Build << 16 | v.Revision;
}
/* the newest installed package of a family */
static BOOL resolve_dependency( const WCHAR *family, PACKAGE_VERSION version, UINT32 archs, WCHAR best[PACKAGE_FULL_MAX + 1] )
{
#if defined(__i386__)
    const UINT32 own = 0x02;
#elif defined(__aarch64__) && !defined(__arm64ec__)
    const UINT32 own = 0x10;
#else
    const UINT32 own = 0x04;
#endif
    WCHAR full[PACKAGE_FULL_MAX + 1], fam[PACKAGE_FAM_MAX + 1];
    struct package_name name;
    UINT64 best_version = 0;
    BOOL found = FALSE;
    LONG err;
    DWORD i, len;
    HKEY key;

    if (!archs) archs = own | 0x01;
    if (RegOpenKeyExW( HKEY_CURRENT_USER, repository, 0, KEY_READ, &key )) return FALSE;
    for (i = 0; ; i++)
    {
        len = ARRAY_SIZE(full);
        if ((err = RegEnumKeyExW( key, i, full, &len, NULL, NULL, NULL, NULL )) == ERROR_MORE_DATA) continue;
        if (err) break;
        if (!parse_full_name( full, &name ) || !(arch_bit( name.arch ) & archs) || version_number( name.version ) < version_number( version )) continue;
        family_of( full, fam );
        if (wcsicmp( fam, family ) || (found && version_number( name.version ) <= best_version) || !package_installed( full )) continue;
        best_version = version_number( name.version );
        lstrcpyW( best, full );
        found = TRUE;
    }
    RegCloseKey( key );
    return found;
}

/* ntdll looks into their folders before all others; call with the lock held */
static void joined_changed(void)
{
    void (WINAPI *set_path)( const WCHAR *before, const WCHAR *after );
    WCHAR *text[2] = { NULL, NULL }, *root;
    struct joined *j;
    UINT32 len[2] = { 0, 0 }, i;

    joined_revision++;
    if (!(set_path = (void *)GetProcAddress( GetModuleHandleW( L"ntdll.dll" ), "myos_set_package_path" ))) return;
    LIST_FOR_EACH_ENTRY( j, &joined_list, struct joined, entry )
    {
        if (!(root = package_value( j->dep->full, NULL, L"PackageRootFolder" ))) continue;
        i = !(j->rank < 0 || (!j->rank && j->first) || j->libraries_first);
        if (!text[i]) text[i] = HeapAlloc( GetProcessHeap(), 0, (lstrlenW( root ) + 2) * sizeof(WCHAR) );
        else
        {
            WCHAR *more = HeapReAlloc( GetProcessHeap(), 0, text[i], (len[i] + lstrlenW( root ) + 2) * sizeof(WCHAR) );
            if (!more) { HeapFree( GetProcessHeap(), 0, root ); continue; }
            text[i] = more;
        }
        if (text[i])
        {
            lstrcpyW( text[i] + len[i], root );
            len[i] += lstrlenW( root );
            text[i][len[i]++] = ';';
            text[i][len[i]] = 0;
        }
        HeapFree( GetProcessHeap(), 0, root );
    }
    set_path( text[0], text[1] );
    HeapFree( GetProcessHeap(), 0, text[0] );
    HeapFree( GetProcessHeap(), 0, text[1] );
}
static struct dependency *find_dependency( const WCHAR *id )
{
    struct dependency *d;
    WCHAR key[ARRAY_SIZE(kept_dependencies) + 50];
    DWORD size, version[4], archs;

    LIST_FOR_EACH_ENTRY( d, &dependencies, struct dependency, entry )
        if (!wcsicmp( d->id, id ) && !(d->deleted && !d->used)) return d;
    if (id[0] != 'P' || lstrlenW( id ) != 38 || wcschr( id, '\\' )) return NULL;
    swprintf( key, ARRAY_SIZE(key), L"%s\\%s", kept_dependencies, id );
    if (!(d = HeapAlloc( GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*d) ))) return NULL;
    lstrcpyW( d->id, id );
    size = sizeof(d->family);
    if (!RegGetValueW( HKEY_CURRENT_USER, key, L"Family", RRF_RT_REG_SZ, NULL, d->family, &size ))
    {
        size = sizeof(version);
        if (!RegGetValueW( HKEY_CURRENT_USER, key, L"Version", RRF_RT_REG_BINARY, NULL, version, &size ) && size == sizeof(version))
        {
            d->version.Major = version[0];
            d->version.Minor = version[1];
            d->version.Build = version[2];
            d->version.Revision = version[3];
            size = sizeof(archs);
            if (!RegGetValueW( HKEY_CURRENT_USER, key, L"Processors", RRF_RT_REG_DWORD, NULL, &archs, &size )) d->archs = archs;
            list_add_tail( &dependencies, &d->entry );
            return d;
        }
    }
    HeapFree( GetProcessHeap(), 0, d );
    return NULL;
}
/* dependencies on a file or a registry key are for later runs, too */
static BOOL keep_dependency( const struct dependency *d, UINT32 kind, const WCHAR *artifact )
{
    WCHAR key[ARRAY_SIZE(kept_dependencies) + 50];
    DWORD version[4] = { d->version.Major, d->version.Minor, d->version.Build, d->version.Revision }, archs = d->archs;
    HKEY hkey;

    swprintf( key, ARRAY_SIZE(key), L"%s\\%s", kept_dependencies, d->id );
    if (RegCreateKeyExW( HKEY_CURRENT_USER, key, 0, NULL, 0, KEY_WRITE, NULL, &hkey, NULL )) return FALSE;
    RegSetValueExW( hkey, L"Family", 0, REG_SZ, (const BYTE *)d->family, (lstrlenW( d->family ) + 1) * sizeof(WCHAR) );
    RegSetValueExW( hkey, L"Version", 0, REG_BINARY, (const BYTE *)version, sizeof(version) );
    RegSetValueExW( hkey, L"Processors", 0, REG_DWORD, (const BYTE *)&archs, sizeof(archs) );
    RegSetValueExW( hkey, kind == 1 ? L"File" : L"Key", 0, REG_SZ, (const BYTE *)artifact, (lstrlenW( artifact ) + 1) * sizeof(WCHAR) );
    RegCloseKey( hkey );
    return TRUE;
}
static BOOL registry_key_there( const WCHAR *path )
{
    static const struct { const WCHAR *name; HKEY key; } roots[] =
    {
        { L"HKLM\\", HKEY_LOCAL_MACHINE }, { L"HKCU\\", HKEY_CURRENT_USER }, { L"HKCR\\", HKEY_CLASSES_ROOT }, { L"HKU\\", HKEY_USERS },
    };
    UINT32 i;
    HKEY key;

    for (i = 0; i < ARRAY_SIZE(roots); i++)
    {
        if (wcsnicmp( path, roots[i].name, lstrlenW( roots[i].name ) )) continue;
        if (RegOpenKeyExW( roots[i].key, path + lstrlenW( roots[i].name ), 0, KEY_READ, &key )) return FALSE;
        RegCloseKey( key );
        return TRUE;
    }
    return FALSE;
}

/***********************************************************************
 *         TryCreatePackageDependency   (kernelbase.@)
 */
HRESULT WINAPI TryCreatePackageDependency( PSID user, const WCHAR *family, PACKAGE_VERSION version, UINT32 archs, UINT32 kind,
                                           const WCHAR *artifact, UINT32 options, WCHAR **id )
{
    WCHAR full[PACKAGE_FULL_MAX + 1];
    struct dependency *d;
    LARGE_INTEGER counter;
    ULONG seed;
    UINT32 n;
    GUID guid;

    TRACE( "(%p %s %u.%u.%u.%u %#x %u %s %#x %p)\n", user, debugstr_w(family), version.Major, version.Minor, version.Build, version.Revision,
           archs, kind, debugstr_w(artifact), options, id );
    if (!id) return E_INVALIDARG;
    *id = NULL;
    if (!family || kind > 2 || (kind && !artifact)) return E_INVALIDARG;
    if (kind == 1 && (!artifact[0] || (artifact[1] != ':' && artifact[1] != '\\') || GetFileAttributesW( artifact ) == INVALID_FILE_ATTRIBUTES))
        return 0x8007078b;
    if (kind == 2 && !registry_key_there( artifact )) return HRESULT_FROM_WIN32( ERROR_FILE_NOT_FOUND );
    if (!(options & 1 /* DoNotVerifyDependencyResolution */) &&
        (!parse_family( family, lstrlenW( family ), &n ) || !resolve_dependency( family, version, 0x3f /* the processor counts only when a program joins it */, full )))
        return 0x80670016;  /* STATEREPOSITORY_E_DEPENDENCY_NOT_RESOLVED */
    if (lstrlenW( family ) > PACKAGE_FAM_MAX) return E_INVALIDARG;
    if (!(d = HeapAlloc( GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*d) ))) return E_OUTOFMEMORY;
    NtQueryPerformanceCounter( &counter, NULL );            /* a name that nobody else has; no secret */
    seed = counter.LowPart ^ GetCurrentProcessId() << 12 ^ GetCurrentThreadId() << 20 ^ (UINT32)(UINT_PTR)d;
    for (n = 0; n < 4; n++) ((UINT32 *)&guid)[n] = RtlRandom( &seed ) << 9 ^ RtlRandom( &seed );
    guid.Data3 = (guid.Data3 & 0x0fff) | 0x4000;
    guid.Data4[0] = (guid.Data4[0] & 0x3f) | 0x80;
    swprintf( d->id, ARRAY_SIZE(d->id), L"%c:%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", kind ? 'P' : 'T', (UINT32)guid.Data1, guid.Data2, guid.Data3,
              guid.Data4[0], guid.Data4[1], guid.Data4[2], guid.Data4[3], guid.Data4[4], guid.Data4[5], guid.Data4[6], guid.Data4[7] );
    lstrcpyW( d->family, family );
    d->version = version;
    d->archs = archs;
    if (!(*id = copy_string( d->id )) || (kind && !keep_dependency( d, kind, artifact )))
    {
        HeapFree( GetProcessHeap(), 0, *id );
        HeapFree( GetProcessHeap(), 0, d );
        *id = NULL;
        return E_OUTOFMEMORY;
    }
    RtlEnterCriticalSection( &joined_section );
    list_add_tail( &dependencies, &d->entry );
    RtlLeaveCriticalSection( &joined_section );
    return S_OK;
}

/***********************************************************************
 *         DeletePackageDependency   (kernelbase.@)
 */
HRESULT WINAPI DeletePackageDependency( const WCHAR *id )
{
    WCHAR key[ARRAY_SIZE(kept_dependencies) + 50];
    struct dependency *d;

    TRACE( "(%s)\n", debugstr_w(id) );
    if (!id) return E_INVALIDARG;
    RtlEnterCriticalSection( &joined_section );
    if ((d = find_dependency( id )))
    {
        if (d->id[0] == 'P')
        {
            swprintf( key, ARRAY_SIZE(key), L"%s\\%s", kept_dependencies, d->id );
            RegDeleteTreeW( HKEY_CURRENT_USER, key );
        }
        d->deleted = TRUE;          /* who uses it keeps it */
        if (!d->used)
        {
            list_remove( &d->entry );
            HeapFree( GetProcessHeap(), 0, d );
        }
    }
    RtlLeaveCriticalSection( &joined_section );
    return S_OK;
}

/***********************************************************************
 *         AddPackageDependency   (kernelbase.@)
 */
HRESULT WINAPI AddPackageDependency( const WCHAR *id, INT32 rank, UINT32 options, void **context, WCHAR **full )
{
    struct joined *new, *j;
    struct dependency *d;
    HRESULT hr = S_OK;

    TRACE( "(%s %d %#x %p %p)\n", debugstr_w(id), rank, options, context, full );
    if (!id || !id[0] || !context) return E_INVALIDARG;
    *context = NULL;
    if (full) *full = NULL;
    if (!(new = HeapAlloc( GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*new) ))) return E_OUTOFMEMORY;
    RtlEnterCriticalSection( &joined_section );
    if (!(d = find_dependency( id ))) hr = HRESULT_FROM_WIN32( ERROR_NOT_FOUND );
    else if (!d->used && !resolve_dependency( d->family, d->version, d->archs, d->full )) hr = 0x80670016;
    else if (full && !(*full = copy_string( d->full ))) hr = E_OUTOFMEMORY;
    if (!hr)
    {
        new->dep = d;
        new->rank = rank;
        new->first = options & 1;   /* PrependIfRankCollision */
        new->libraries_first = !!(options & 0x40000000);    /* MyOS (0337): our own */
        d->used++;
        LIST_FOR_EACH_ENTRY( j, &joined_list, struct joined, entry )
            if (new->first ? j->rank >= rank : j->rank > rank) break;
        list_add_before( &j->entry, &new->entry );
        joined_changed();
        *context = new;
    }
    RtlLeaveCriticalSection( &joined_section );
    if (hr) HeapFree( GetProcessHeap(), 0, new );
    return hr;
}

static struct joined *find_joined( void *context )
{
    struct joined *j;

    LIST_FOR_EACH_ENTRY( j, &joined_list, struct joined, entry ) if (j == context) return j;
    return NULL;
}

/***********************************************************************
 *         RemovePackageDependency   (kernelbase.@)
 */
HRESULT WINAPI RemovePackageDependency( void *context )
{
    struct joined *j;

    TRACE( "(%p)\n", context );
    if (!context) return E_INVALIDARG;
    RtlEnterCriticalSection( &joined_section );
    if ((j = find_joined( context )))
    {
        struct dependency *d = j->dep;

        list_remove( &j->entry );
        joined_changed();
        if (!--d->used) d->full[0] = 0;
        if (!d->used && d->deleted)
        {
            list_remove( &d->entry );
            HeapFree( GetProcessHeap(), 0, d );
        }
        HeapFree( GetProcessHeap(), 0, j );
    }
    RtlLeaveCriticalSection( &joined_section );
    return j ? S_OK : HRESULT_FROM_WIN32( ERROR_NOT_FOUND );
}

/***********************************************************************
 *         GetResolvedPackageFullNameForPackageDependency   (kernelbase.@)
 */
HRESULT WINAPI GetResolvedPackageFullNameForPackageDependency( const WCHAR *id, WCHAR **full )
{
    struct dependency *d;
    HRESULT hr = S_OK;

    TRACE( "(%s %p)\n", debugstr_w(id), full );
    if (!id || !full) return E_INVALIDARG;
    *full = NULL;
    RtlEnterCriticalSection( &joined_section );
    if ((d = find_dependency( id )) && d->used && !(*full = copy_string( d->full ))) hr = E_OUTOFMEMORY;
    RtlLeaveCriticalSection( &joined_section );
    return hr;
}

/***********************************************************************
 *         GetIdForPackageDependencyContext   (kernelbase.@)
 */
HRESULT WINAPI GetIdForPackageDependencyContext( void *context, WCHAR **id )
{
    struct joined *j;
    HRESULT hr = E_INVALIDARG;

    TRACE( "(%p %p)\n", context, id );
    if (!context || !id) return E_INVALIDARG;
    *id = NULL;
    RtlEnterCriticalSection( &joined_section );
    if ((j = find_joined( context ))) hr = (*id = copy_string( j->dep->id )) ? S_OK : E_OUTOFMEMORY;
    RtlLeaveCriticalSection( &joined_section );
    return hr;
}

/***********************************************************************
 *         GetPackageGraphRevisionId   (kernelbase.@)
 */
UINT32 WINAPI GetPackageGraphRevisionId(void)
{
    return joined_revision;
}

/***********************************************************************
 *         TryCreatePackageDependency2   (kernelbase.@)
 *
 * The Windows App SDK takes this function for the sign of Windows 11 24H1 and uses the functions of Windows only then.
 */
HRESULT WINAPI TryCreatePackageDependency2( PSID user, const WCHAR *family, PACKAGE_VERSION version, UINT32 archs, UINT32 kind,
                                            const WCHAR *artifact, UINT32 options, const FILETIME *expiration, WCHAR **id )
{
    return TryCreatePackageDependency( user, family, version, archs, kind, artifact, options, id );
}

/***********************************************************************
 *         AddPackageDependency2   (kernelbase.@)
 */
HRESULT WINAPI AddPackageDependency2( const WCHAR *id, INT32 rank, UINT32 options, void **context, WCHAR **full )
{
    return AddPackageDependency( id, rank, options, context, full );     /* 2 = SpecifiedPackageFamilyOnly: frameworks need no others */
}

/***********************************************************************
 *         GetResolvedPackageFullNameForPackageDependency2   (kernelbase.@)
 */
HRESULT WINAPI GetResolvedPackageFullNameForPackageDependency2( const WCHAR *id, WCHAR **full )
{
    HRESULT hr = GetResolvedPackageFullNameForPackageDependency( id, full );
    return !hr && !*full ? HRESULT_FROM_WIN32( ERROR_NOT_FOUND ) : hr;
}

/***********************************************************************
 *         GetMachineTypeAttributes   (kernelbase.@)
 */
HRESULT WINAPI GetMachineTypeAttributes( USHORT machine, UINT32 *attributes )
{
    USHORT process, native;

    if (!attributes) return E_INVALIDARG;
    if (!IsWow64Process2( GetCurrentProcess(), &process, &native )) return HRESULT_FROM_WIN32( GetLastError() );
    if (machine == native) *attributes = 3;                                     /* programs and drivers */
    else if (machine == IMAGE_FILE_MACHINE_I386) *attributes = 1 | 4;           /* programs, under WoW64 */
    else if (machine == IMAGE_FILE_MACHINE_AMD64 && native == IMAGE_FILE_MACHINE_ARM64) *attributes = 1;
    else *attributes = 0;
    return S_OK;
}

/* the names of the joined packages, in their order; before: how many come before the program's own package */
static WCHAR (*joined_names( UINT32 *count, UINT32 *before ))[PACKAGE_FULL_MAX + 1]
{
    WCHAR (*ret)[PACKAGE_FULL_MAX + 1] = NULL;
    struct joined *j;
    UINT32 n = 0;

    *before = 0;
    RtlEnterCriticalSection( &joined_section );
    *count = list_count( &joined_list );
    if (*count && (ret = HeapAlloc( GetProcessHeap(), 0, *count * sizeof(*ret) )))
        LIST_FOR_EACH_ENTRY( j, &joined_list, struct joined, entry )
        {
            if (j->rank < 0 || (!j->rank && j->first)) ++*before;
            lstrcpyW( ret[n++], j->dep->full );
        }
    RtlLeaveCriticalSection( &joined_section );
    return ret;
}

/* the package itself (0x10) and the frameworks it uses (0x20), in the manifest's order; own: and those that this program has joined since (0x100000) */
static LONG give_infos( const WCHAR *full, BOOL own, UINT32 flags, UINT32 *len, BYTE *buffer, UINT32 *count )
{
    WCHAR *frameworks, *p, *next, family[PACKAGE_FAM_MAX + 1], *root, *publisher, (*joined)[PACKAGE_FULL_MAX + 1] = NULL;
    struct packer pack = { buffer, *len, 0 };
    UINT32 want = flags & 0x200f0, n = 0, i, joined_count = 0, joined_before = 0, first, last;
    const WCHAR **names;
    struct package_name name;

    if (!want) want = 0x30;
    if (own && (flags & 0x100000) && (want & 0x20) && !(joined = joined_names( &joined_count, &joined_before )) && joined_count) return ERROR_OUTOFMEMORY;
    if (!(names = HeapAlloc( GetProcessHeap(), 0, (joined_count + 32) * sizeof(*names) )))
    {
        HeapFree( GetProcessHeap(), 0, joined );
        return ERROR_OUTOFMEMORY;
    }
    if ((flags & 0x180000) == 0x100000) full = NULL;        /* only packages that were added while the program runs */
    for (i = 0; i < joined_before; i++) names[n++] = joined[i];
    first = n;
    if (full && (want & 0x10)) names[n++] = full;
    frameworks = full && (want & 0x20) ? package_value( full, NULL, L"Frameworks" ) : NULL;
    for (p = frameworks; p && *p && n < first + 32; p = next)
    {
        for (next = p; *next && *next != ';'; next++) ;
        if (*next) *next++ = 0;
        names[n++] = p;
    }
    last = n;
    for (i = joined_before; i < joined_count; i++) names[n++] = joined[i];
    pack.used = n * sizeof(MYOS_PACKAGE_INFO);
    for (i = 0; i < n; i++)
    {
        MYOS_PACKAGE_INFO info;

        memset( &info, 0, sizeof(info) );
        memset( &name, 0, sizeof(name) );
        parse_full_name( names[i], &name );
        family_of( names[i], family );
        root = package_value( names[i], NULL, L"PackageRootFolder" );
        publisher = package_value( names[i], NULL, L"Publisher" );
        info.flags = i < first || i >= last ? 0x11 : names[i] == full ? 0x10 : 0x21;
        info.path = put_string( &pack, root ? root : L"" );
        info.full = put_string( &pack, names[i] );
        info.family = put_string( &pack, family );
        put_id( &pack, &info.id, &name, publisher ? publisher : L"", FALSE );
        HeapFree( GetProcessHeap(), 0, root );
        HeapFree( GetProcessHeap(), 0, publisher );
        if (buffer && pack.used <= pack.room) ((MYOS_PACKAGE_INFO *)buffer)[i] = info;
    }
    HeapFree( GetProcessHeap(), 0, frameworks );
    HeapFree( GetProcessHeap(), 0, joined );
    HeapFree( GetProcessHeap(), 0, names );
    *len = pack.used;
    if (count) *count = n;
    return pack.used > pack.room ? ERROR_INSUFFICIENT_BUFFER : ERROR_SUCCESS;
}

/***********************************************************************
 *         GetPackageFullName   (kernelbase.@)
 */
LONG WINAPI /* DECLSPEC_HOTPATCH */ GetPackageFullName( HANDLE process, UINT32 *length, WCHAR *name )
{
    WCHAR full[PACKAGE_FULL_MAX + 1];

    TRACE( "(%p %p %p)\n", process, length, name );
    if (!length || (!name && *length)) return ERROR_INVALID_PARAMETER;
    if (!package_of_process( process, full, NULL, 0 )) return APPMODEL_ERROR_NO_PACKAGE;
    return give_string( full, length, name );
}

/***********************************************************************
 *         GetCurrentPackageFullName   (kernelbase.@)
 */
LONG WINAPI /* DECLSPEC_HOTPATCH */ GetCurrentPackageFullName( UINT32 *length, WCHAR *name )
{
    return GetPackageFullName( GetCurrentProcess(), length, name );
}

/***********************************************************************
 *         GetPackageFullNameFromToken   (kernelbase.@)
 */
LONG WINAPI GetPackageFullNameFromToken( HANDLE token, UINT32 *length, WCHAR *name )
{
    return GetPackageFullName( GetCurrentProcess(), length, name );
}

/***********************************************************************
 *         GetPackageFamilyName   (kernelbase.@)
 */
LONG WINAPI /* DECLSPEC_HOTPATCH */ GetPackageFamilyName( HANDLE process, UINT32 *length, WCHAR *name )
{
    WCHAR full[PACKAGE_FULL_MAX + 1], family[PACKAGE_FAM_MAX + 1];

    TRACE( "(%p %p %p)\n", process, length, name );
    if (!length || (!name && *length)) return ERROR_INVALID_PARAMETER;
    if (!package_of_process( process, full, NULL, 0 )) return APPMODEL_ERROR_NO_PACKAGE;
    family_of( full, family );
    return give_string( family, length, name );
}

/***********************************************************************
 *         GetCurrentPackageFamilyName   (kernelbase.@)
 */
LONG WINAPI /* DECLSPEC_HOTPATCH */ GetCurrentPackageFamilyName( UINT32 *length, WCHAR *name )
{
    return GetPackageFamilyName( GetCurrentProcess(), length, name );
}

/***********************************************************************
 *         GetPackageFamilyNameFromToken   (kernelbase.@)
 */
LONG WINAPI GetPackageFamilyNameFromToken( HANDLE token, UINT32 *length, WCHAR *name )
{
    return GetPackageFamilyName( GetCurrentProcess(), length, name );
}

/***********************************************************************
 *         GetApplicationUserModelId   (kernelbase.@)
 */
LONG WINAPI GetApplicationUserModelId( HANDLE process, UINT32 *length, WCHAR *id )
{
    WCHAR full[PACKAGE_FULL_MAX + 1], family[PACKAGE_FAM_MAX + 1], path[MAX_PATH], app[100], buffer[200];

    TRACE( "(%p %p %p)\n", process, length, id );
    if (!length || (!id && *length)) return ERROR_INVALID_PARAMETER;
    if (!package_of_process( process, full, path, ARRAY_SIZE(path) ) || !app_of_program( full, path, app, ARRAY_SIZE(app) ))
        return APPMODEL_ERROR_NO_APPLICATION;
    family_of( full, family );
    swprintf( buffer, ARRAY_SIZE(buffer), L"%s!%s", family, app );
    return give_string( buffer, length, id );
}

/***********************************************************************
 *         GetCurrentApplicationUserModelId   (kernelbase.@)
 */
LONG WINAPI /* DECLSPEC_HOTPATCH */ GetCurrentApplicationUserModelId( UINT32 *length, WCHAR *id )
{
    return GetApplicationUserModelId( GetCurrentProcess(), length, id );
}

/***********************************************************************
 *         GetApplicationUserModelIdFromToken   (kernelbase.@)
 */
LONG WINAPI GetApplicationUserModelIdFromToken( HANDLE token, UINT32 *length, WCHAR *id )
{
    return GetApplicationUserModelId( GetCurrentProcess(), length, id );
}

/***********************************************************************
 *         GetPackageId   (kernelbase.@)
 */
LONG WINAPI GetPackageId( HANDLE process, UINT32 *len, BYTE *buffer )
{
    WCHAR full[PACKAGE_FULL_MAX + 1];

    TRACE( "(%p %p %p)\n", process, len, buffer );
    if (!len || (!buffer && *len)) return ERROR_INVALID_PARAMETER;
    if (!package_of_process( process, full, NULL, 0 )) return APPMODEL_ERROR_NO_PACKAGE;
    return give_id( full, FALSE, len, buffer );
}

/***********************************************************************
 *         GetCurrentPackageId   (kernelbase.@)
 */
LONG WINAPI /* DECLSPEC_HOTPATCH */ GetCurrentPackageId( UINT32 *len, BYTE *buffer )
{
    return GetPackageId( GetCurrentProcess(), len, buffer );
}

/***********************************************************************
 *         GetCurrentPackageInfo   (kernelbase.@)
 */
LONG WINAPI GetCurrentPackageInfo( const UINT32 flags, UINT32 *buffer_size, BYTE *buffer, UINT32 *count )
{
    WCHAR full[PACKAGE_FULL_MAX + 1];

    TRACE( "(%#x %p %p %p)\n", flags, buffer_size, buffer, count );
    if (!buffer_size || (!buffer && *buffer_size)) return ERROR_INVALID_PARAMETER;
    if (!package_of_process( GetCurrentProcess(), full, NULL, 0 ))
    {
        if (!(flags & 0x100000) || list_empty( &joined_list )) return APPMODEL_ERROR_NO_PACKAGE;
        return give_infos( NULL, TRUE, flags, buffer_size, buffer, count );
    }
    return give_infos( full, TRUE, flags, buffer_size, buffer, count );
}

/***********************************************************************
 *         GetCurrentPackageInfo2   (kernelbase.@)
 */
LONG WINAPI GetCurrentPackageInfo2( const UINT32 flags, UINT32 path_type, UINT32 *buffer_size, BYTE *buffer, UINT32 *count )
{
    return GetCurrentPackageInfo( flags, buffer_size, buffer, count );
}

/***********************************************************************
 *         GetCurrentPackageInfo3   (kernelbase.@)
 */
HRESULT WINAPI GetCurrentPackageInfo3( UINT32 flags, UINT32 type, UINT32 *buffer_size, void *buffer, UINT32 *count )
{
    if (!buffer_size || (!buffer && *buffer_size)) return E_INVALIDARG;
    if (type <= 2) return HRESULT_FROM_WIN32( GetCurrentPackageInfo2( flags, type, buffer_size, buffer, count ));
    if (count) *count = 0;
    if (type < 16) return E_INVALIDARG;     /* folders outside of the package */
    if (type > 16)
    {
        *buffer_size = 0;
        return S_OK;
    }
    if (*buffer_size < sizeof(UINT32))
    {
        *buffer_size = sizeof(UINT32);
        return HRESULT_FROM_WIN32( ERROR_INSUFFICIENT_BUFFER );
    }
    *(UINT32 *)buffer = joined_revision;    /* PackageInfoType_PackageInfoGeneration */
    *buffer_size = sizeof(UINT32);
    return S_OK;
}

/***********************************************************************
 *         GetPackagePathByFullName   (kernelbase.@)
 */
LONG WINAPI GetPackagePathByFullName(const WCHAR *name, UINT32 *len, WCHAR *path)
{
    struct package_name parsed;
    WCHAR *root;
    LONG ret;

    TRACE( "(%s %p %p)\n", debugstr_w(name), len, path );
    if (!len || !name || (!path && *len) || !parse_full_name( name, &parsed )) return ERROR_INVALID_PARAMETER;
    if (!(root = package_value( name, NULL, L"PackageRootFolder" ))) return ERROR_NOT_FOUND;
    ret = give_string( root, len, path );
    HeapFree( GetProcessHeap(), 0, root );
    return ret;
}

/***********************************************************************
 *         GetPackagePathByFullName2   (kernelbase.@)
 */
LONG WINAPI GetPackagePathByFullName2( const WCHAR *name, UINT32 path_type, UINT32 *len, WCHAR *path )
{
    if (path_type != 0 && path_type != 2) return ERROR_NOT_FOUND;       /* the folder of the installation, the one that counts */
    return GetPackagePathByFullName( name, len, path );
}

/***********************************************************************
 *         GetStagedPackagePathByFullName   (kernelbase.@)
 */
LONG WINAPI GetStagedPackagePathByFullName( const WCHAR *name, UINT32 *len, WCHAR *path )
{
    return GetPackagePathByFullName( name, len, path );
}

/***********************************************************************
 *         GetStagedPackagePathByFullName2   (kernelbase.@)
 */
LONG WINAPI GetStagedPackagePathByFullName2( const WCHAR *name, UINT32 path_type, UINT32 *len, WCHAR *path )
{
    return GetPackagePathByFullName2( name, path_type, len, path );
}

/***********************************************************************
 *         GetStagedPackageOrigin   (kernelbase.@)
 */
LONG WINAPI GetStagedPackageOrigin( const WCHAR *name, UINT32 *origin )
{
    struct package_name parsed;

    TRACE( "(%s %p)\n", debugstr_w(name), origin );
    if (!origin || !parse_full_name( name, &parsed )) return ERROR_INVALID_PARAMETER;
    if (!package_installed( name )) return 4400;    /* the repository does not know it */
    *origin = 5;                                    /* signed by its maker, not by the Store */
    return ERROR_SUCCESS;
}

/***********************************************************************
 *         GetCurrentPackagePath   (kernelbase.@)
 */
LONG WINAPI /* DECLSPEC_HOTPATCH */ GetCurrentPackagePath( UINT32 *length, WCHAR *path )
{
    WCHAR full[PACKAGE_FULL_MAX + 1];

    TRACE( "(%p %p)\n", length, path );
    if (!length || (!path && *length)) return ERROR_INVALID_PARAMETER;
    if (!package_of_process( GetCurrentProcess(), full, NULL, 0 )) return APPMODEL_ERROR_NO_PACKAGE;
    return GetPackagePathByFullName( full, length, path );
}

/***********************************************************************
 *         GetCurrentPackagePath2   (kernelbase.@)
 */
LONG WINAPI GetCurrentPackagePath2( UINT32 path_type, UINT32 *length, WCHAR *path )
{
    if (path_type != 0 && path_type != 2) return ERROR_NOT_FOUND;
    return GetCurrentPackagePath( length, path );
}

/***********************************************************************
 *         PackageFullNameFromId   (kernelbase.@)
 */
LONG WINAPI PackageFullNameFromId( const PACKAGE_ID *id, UINT32 *len, WCHAR *name )
{
    WCHAR pubid[PACKAGE_PUBID_LEN + 1], buffer[PACKAGE_FULL_MAX + 1];
    const WCHAR *resource;
    UINT32 i;

    TRACE( "(%p %p %p)\n", id, len, name );
    if (!id || !len || (!name && *len) || !id->name || !name_part_ok( id->name, lstrlenW( id->name ), 3, PACKAGE_NAME_MAX )) return ERROR_INVALID_PARAMETER;
    resource = id->resourceId ? id->resourceId : L"";
    if (lstrcmpW( resource, L"~" ) && !name_part_ok( resource, lstrlenW( resource ), 0, PACKAGE_RES_MAX )) return ERROR_INVALID_PARAMETER;
    for (i = 0; i < ARRAY_SIZE(arch_names) && arch_names[i].code != id->processorArchitecture; i++) ;
    if (i == ARRAY_SIZE(arch_names)) return ERROR_INVALID_PARAMETER;
    if (id->publisherId && pubid_ok( id->publisherId, lstrlenW( id->publisherId ) )) lstrcpyW( pubid, id->publisherId );
    else if (!id->publisher || !publisher_id( id->publisher, pubid )) return ERROR_INVALID_PARAMETER;
    swprintf( buffer, ARRAY_SIZE(buffer), L"%s_%u.%u.%u.%u_%s_%s_%s", id->name, id->version.Major, id->version.Minor, id->version.Build,
              id->version.Revision, arch_names[i].name, resource, pubid );
    return give_string( buffer, len, name );
}

/***********************************************************************
 *         PackageFamilyNameFromId   (kernelbase.@)
 */
LONG WINAPI PackageFamilyNameFromId( const PACKAGE_ID *id, UINT32 *len, WCHAR *name )
{
    WCHAR pubid[PACKAGE_PUBID_LEN + 1], buffer[PACKAGE_FAM_MAX + 1];

    TRACE( "(%p %p %p)\n", id, len, name );
    if (!id || !len || (!name && *len) || !id->name || !name_part_ok( id->name, lstrlenW( id->name ), 3, PACKAGE_NAME_MAX )) return ERROR_INVALID_PARAMETER;
    if (id->publisherId && pubid_ok( id->publisherId, lstrlenW( id->publisherId ) )) lstrcpyW( pubid, id->publisherId );
    else if (!id->publisher || !publisher_id( id->publisher, pubid )) return ERROR_INVALID_PARAMETER;
    swprintf( buffer, ARRAY_SIZE(buffer), L"%s_%s", id->name, pubid );
    return give_string( buffer, len, name );
}

/***********************************************************************
 *         PackageFamilyNameFromFullName   (kernelbase.@)
 */
LONG WINAPI PackageFamilyNameFromFullName( const WCHAR *full, UINT32 *len, WCHAR *name )
{
    WCHAR family[PACKAGE_FAM_MAX + 1];
    struct package_name parsed;

    TRACE( "(%s %p %p)\n", debugstr_w(full), len, name );
    if (!len || (!name && *len) || !parse_full_name( full, &parsed )) return ERROR_INVALID_PARAMETER;
    family_of( full, family );
    return give_string( family, len, name );
}

/***********************************************************************
 *         PackageNameAndPublisherIdFromFamilyName   (kernelbase.@)
 */
LONG WINAPI PackageNameAndPublisherIdFromFamilyName( const WCHAR *family, UINT32 *name_len, WCHAR *name, UINT32 *id_len, WCHAR *id )
{
    WCHAR buffer[PACKAGE_NAME_MAX + 1];
    LONG ret, ret2;
    UINT32 n;

    TRACE( "(%s %p %p %p %p)\n", debugstr_w(family), name_len, name, id_len, id );
    if (!family || !name_len || !id_len || (!name && *name_len) || (!id && *id_len) || !parse_family( family, lstrlenW( family ), &n )) return ERROR_INVALID_PARAMETER;
    lstrcpynW( buffer, family, n + 1 );
    ret = give_string( buffer, name_len, name );
    ret2 = give_string( family + n + 1, id_len, id );
    return ret ? ret : ret2;
}

/***********************************************************************
 *         FormatApplicationUserModelId   (kernelbase.@)
 */
LONG WINAPI FormatApplicationUserModelId( const WCHAR *family, const WCHAR *app, UINT32 *len, WCHAR *id )
{
    WCHAR buffer[PACKAGE_FAM_MAX + 80];
    UINT32 n;

    TRACE( "(%s %s %p %p)\n", debugstr_w(family), debugstr_w(app), len, id );
    if (!family || !app || !len || (!id && *len) || !parse_family( family, lstrlenW( family ), &n ) || !app_id_ok( app, lstrlenW( app ) )) return ERROR_INVALID_PARAMETER;
    swprintf( buffer, ARRAY_SIZE(buffer), L"%s!%s", family, app );
    return give_string( buffer, len, id );
}

/***********************************************************************
 *         ParseApplicationUserModelId   (kernelbase.@)
 */
LONG WINAPI ParseApplicationUserModelId( const WCHAR *id, UINT32 *family_len, WCHAR *family, UINT32 *app_len, WCHAR *app )
{
    WCHAR buffer[PACKAGE_FAM_MAX + 1];
    const WCHAR *mark;
    LONG ret, ret2;
    UINT32 n;

    TRACE( "(%s %p %p %p %p)\n", debugstr_w(id), family_len, family, app_len, app );
    if (!id || !family_len || !app_len || (!family && *family_len) || (!app && *app_len) || !(mark = wcschr( id, '!' )) || mark - id > PACKAGE_FAM_MAX ||
        !parse_family( id, mark - id, &n ) || !app_id_ok( mark + 1, lstrlenW( mark + 1 ) )) return ERROR_INVALID_PARAMETER;
    lstrcpynW( buffer, id, mark - id + 1 );
    ret = give_string( buffer, family_len, family );
    ret2 = give_string( mark + 1, app_len, app );
    return ret ? ret : ret2;
}

/***********************************************************************
 *         VerifyPackageFullName   (kernelbase.@)
 */
LONG WINAPI VerifyPackageFullName( const WCHAR *name )
{
    struct package_name parsed;
    return parse_full_name( name, &parsed ) ? ERROR_SUCCESS : ERROR_INVALID_PARAMETER;
}

/***********************************************************************
 *         VerifyPackageFamilyName   (kernelbase.@)
 */
LONG WINAPI VerifyPackageFamilyName( const WCHAR *name )
{
    UINT32 n;
    return name && parse_family( name, lstrlenW( name ), &n ) ? ERROR_SUCCESS : ERROR_INVALID_PARAMETER;
}

/***********************************************************************
 *         VerifyPackageId   (kernelbase.@)
 */
LONG WINAPI VerifyPackageId( const PACKAGE_ID *id )
{
    WCHAR buffer[PACKAGE_FULL_MAX + 1];
    UINT32 len = ARRAY_SIZE(buffer);
    return PackageFullNameFromId( id, &len, buffer );
}

/***********************************************************************
 *         VerifyPackageRelativeApplicationId   (kernelbase.@)
 */
LONG WINAPI VerifyPackageRelativeApplicationId( const WCHAR *id )
{
    return id && app_id_ok( id, lstrlenW( id ) ) ? ERROR_SUCCESS : ERROR_INVALID_PARAMETER;
}

/***********************************************************************
 *         VerifyApplicationUserModelId   (kernelbase.@)
 */
LONG WINAPI VerifyApplicationUserModelId( const WCHAR *id )
{
    WCHAR family[PACKAGE_FAM_MAX + 1], app[80];
    UINT32 len = ARRAY_SIZE(family), len2 = ARRAY_SIZE(app);
    return ParseApplicationUserModelId( id, &len, family, &len2, app );
}

/***********************************************************************
 *         GetPackagePath   (kernelbase.@)
 */
LONG WINAPI GetPackagePath( const PACKAGE_ID *id, const UINT32 reserved, UINT32 *len, WCHAR *path )
{
    WCHAR full[PACKAGE_FULL_MAX + 1];
    UINT32 n = ARRAY_SIZE(full);

    if (reserved || PackageFullNameFromId( id, &n, full )) return ERROR_INVALID_PARAMETER;
    return GetPackagePathByFullName( full, len, path );
}

/***********************************************************************
 *         FindPackagesByPackageFamily   (kernelbase.@)
 */
LONG WINAPI FindPackagesByPackageFamily( const WCHAR *family, UINT32 filters, UINT32 *count, WCHAR **names, UINT32 *buffer_len, WCHAR *buffer, UINT32 *properties )
{
    WCHAR full[PACKAGE_FULL_MAX + 1], fam[PACKAGE_FAM_MAX + 1];
    UINT32 i, n = 0, used = 0, room, slots;
    HKEY key;

    TRACE( "(%s %#x %p %p %p %p %p)\n", debugstr_w(family), filters, count, names, buffer_len, buffer, properties );
    if (!family || !count || !buffer_len || (!names && *count) || (!buffer && *buffer_len) || !parse_family( family, lstrlenW( family ), &i )) return ERROR_INVALID_PARAMETER;
    room = *buffer_len;
    slots = *count;
    if (!RegOpenKeyExW( HKEY_CURRENT_USER, repository, 0, KEY_READ, &key ))
    {
        for (i = 0; ; i++)
        {
            DWORD len = ARRAY_SIZE(full);
            LONG err = RegEnumKeyExW( key, i, full, &len, NULL, NULL, NULL, NULL );
            if (err == ERROR_MORE_DATA) continue;
            if (err) break;
            family_of( full, fam );
            if (wcsicmp( fam, family )) continue;
            if (n < slots && used + len + 1 <= room)
            {
                names[n] = buffer + used;
                memcpy( buffer + used, full, (len + 1) * sizeof(WCHAR) );
                if (properties) properties[n] = 0;
            }
            used += len + 1;
            n++;
        }
        RegCloseKey( key );
    }
    *count = n;
    *buffer_len = used;
    return n > slots || used > room ? ERROR_INSUFFICIENT_BUFFER : ERROR_SUCCESS;
}

/***********************************************************************
 *         GetPackagesByPackageFamily   (kernelbase.@)
 */
LONG WINAPI DECLSPEC_HOTPATCH GetPackagesByPackageFamily(const WCHAR *family_name, UINT32 *count,
                                                         WCHAR **full_names, UINT32 *buffer_len, WCHAR *buffer)
{
    return FindPackagesByPackageFamily( family_name, 0x30, count, full_names, buffer_len, buffer, NULL );
}

/***********************************************************************
 *         OpenPackageInfoByFullName   (kernelbase.@)
 */
LONG WINAPI OpenPackageInfoByFullName( const WCHAR *name, const UINT32 reserved, void **ref )
{
    struct package_name parsed;
    WCHAR *copy;

    TRACE( "(%s %#x %p)\n", debugstr_w(name), reserved, ref );
    if (!ref || reserved || !parse_full_name( name, &parsed )) return ERROR_INVALID_PARAMETER;
    if (!package_installed( name )) return ERROR_NOT_FOUND;
    if (!(copy = HeapAlloc( GetProcessHeap(), 0, (lstrlenW( name ) + 1) * sizeof(WCHAR) ))) return ERROR_OUTOFMEMORY;
    lstrcpyW( copy, name );
    *ref = copy;
    return ERROR_SUCCESS;
}

/***********************************************************************
 *         OpenPackageInfoByFullNameForUser   (kernelbase.@)
 */
LONG WINAPI OpenPackageInfoByFullNameForUser( PSID user, const WCHAR *name, const UINT32 reserved, void **ref )
{
    return OpenPackageInfoByFullName( name, reserved, ref );
}

/***********************************************************************
 *         ClosePackageInfo   (kernelbase.@)
 */
LONG WINAPI ClosePackageInfo( void *ref )
{
    if (!ref) return ERROR_INVALID_PARAMETER;
    HeapFree( GetProcessHeap(), 0, ref );
    return ERROR_SUCCESS;
}

/***********************************************************************
 *         GetPackageInfo   (kernelbase.@)
 */
LONG WINAPI GetPackageInfo( void *ref, const UINT32 flags, UINT32 *buffer_size, BYTE *buffer, UINT32 *count )
{
    if (!ref || !buffer_size || (!buffer && *buffer_size)) return ERROR_INVALID_PARAMETER;
    return give_infos( ref, FALSE, flags, buffer_size, buffer, count );
}

/***********************************************************************
 *         GetPackageInfo2   (kernelbase.@)
 */
LONG WINAPI GetPackageInfo2( void *ref, const UINT32 flags, UINT32 path_type, UINT32 *buffer_size, BYTE *buffer, UINT32 *count )
{
    return GetPackageInfo( ref, flags, buffer_size, buffer, count );
}

/***********************************************************************
 *         GetPackageInfo3   (kernelbase.@)
 */
HRESULT WINAPI GetPackageInfo3( void *ref, const UINT32 flags, UINT32 type, UINT32 *buffer_size, BYTE *buffer, UINT32 *count )
{
    if (type > 5) return HRESULT_FROM_WIN32( ERROR_NOT_SUPPORTED );
    if (type == 1) return 0x80073d5b;       /* APPMODEL_ERROR_NO_MUTABLE_DIRECTORY */
    return HRESULT_FROM_WIN32( GetPackageInfo( ref, flags, buffer_size, buffer, count ));
}

/***********************************************************************
 *         GetPackageApplicationIds   (kernelbase.@)
 */
LONG WINAPI GetPackageApplicationIds( void *ref, UINT32 *buffer_size, BYTE *buffer, UINT32 *count )
{
    WCHAR *list, *p, *next, family[PACKAGE_FAM_MAX + 1], id[200], *s;
    struct packer pack;
    UINT32 n = 0, i = 0;

    TRACE( "(%p %p %p %p)\n", ref, buffer_size, buffer, count );
    if (!ref || !buffer_size || (!buffer && *buffer_size)) return ERROR_INVALID_PARAMETER;
    family_of( ref, family );
    list = package_value( ref, NULL, L"Applications" );
    for (p = list; p && *p; p++) if (*p == ';') n++;
    if (list && *list) n++;
    pack.base = buffer; pack.room = *buffer_size; pack.used = n * sizeof(WCHAR *);
    for (p = list; p && *p; p = next)
    {
        for (next = p; *next && *next != ';'; next++) ;
        if (*next) *next++ = 0;
        swprintf( id, ARRAY_SIZE(id), L"%s!%s", family, p );
        s = put_string( &pack, id );
        if (s) ((WCHAR **)buffer)[i] = s;
        i++;
    }
    HeapFree( GetProcessHeap(), 0, list );
    *buffer_size = pack.used;
    if (count) *count = n;
    return pack.used > pack.room ? ERROR_INSUFFICIENT_BUFFER : ERROR_SUCCESS;
}

/***********************************************************************
 *         CheckIsMSIXPackage   (kernelbase.@)
 */
HRESULT WINAPI CheckIsMSIXPackage( const WCHAR *full, BOOL *msix )
{
    struct package_name parsed;

    if (!msix || !parse_full_name( full, &parsed )) return E_INVALIDARG;
    *msix = package_installed( full );
    return *msix ? S_OK : HRESULT_FROM_WIN32( ERROR_NOT_FOUND );
}

/***********************************************************************
 *         PackageIdFromFullName   (kernelbase.@)
 */
LONG WINAPI PackageIdFromFullName(const WCHAR *full_name, UINT32 flags, UINT32 *buffer_length, BYTE *buffer)
{
    TRACE("full_name %s, flags %#x, buffer_length %p, buffer %p.\n",
            debugstr_w(full_name), flags, buffer_length, buffer);

    if (!full_name || !buffer_length || (!buffer && *buffer_length) || (flags & ~0x100)) return ERROR_INVALID_PARAMETER;
    return give_id( full_name, !(flags & 0x100), buffer_length, buffer );
}


/***********************************************************************
 *         IsDeveloperModeEnabled   (kernelbase.@)
 */
HRESULT WINAPI IsDeveloperModeEnabled( BOOL *enabled )
{
    DWORD value = 0, size = sizeof(value);

    TRACE( "%p\n", enabled );
    if (!enabled) return E_INVALIDARG;
    RegGetValueW( HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\CurrentVersion\\AppModelUnlock",
                  L"AllowDevelopmentWithoutDevLicense", RRF_RT_REG_DWORD, NULL, &value, &size );
    *enabled = !!value;
    return S_OK;
}


/***********************************************************************
 *         IsSideloadingEnabled   (kernelbase.@)
 *
 * MyOS (0273): the answers of a Windows 11 that no policy looks after
 */
HRESULT WINAPI IsSideloadingEnabled( BOOL *enabled )
{
    TRACE( "%p\n", enabled );
    if (!enabled) return E_INVALIDARG;
    *enabled = TRUE;
    return S_OK;
}


/***********************************************************************
 *         IsDeveloperModePolicyApplied   (kernelbase.@)
 */
HRESULT WINAPI IsDeveloperModePolicyApplied( BOOL *enabled )
{
    TRACE( "%p\n", enabled );
    if (!enabled) return E_INVALIDARG;
    *enabled = FALSE;
    return S_OK;
}


/***********************************************************************
 *         IsSideloadingPolicyApplied   (kernelbase.@)
 */
HRESULT WINAPI IsSideloadingPolicyApplied( BOOL *enabled )
{
    TRACE( "%p\n", enabled );
    if (!enabled) return E_INVALIDARG;
    *enabled = FALSE;
    return S_OK;
}


/***********************************************************************
 *         TerminateProcessOnMemoryExhaustion   (kernelbase.@)
 *
 * MyOS (0273): on Windows 11 the process is gone with this code whatever the size; no handler is asked.
 */
void WINAPI TerminateProcessOnMemoryExhaustion( SIZE_T size )
{
    ERR( "%Iu bytes were not to be had\n", size );
    TerminateProcess( GetCurrentProcess(), 0xc00001ad /* STATUS_FATAL_MEMORY_EXHAUSTION */ );
}


/***********************************************************************
 *         GetSystemMetadataPathForPackage   (kernelbase.@)
 */
LONG WINAPI GetSystemMetadataPathForPackage( const WCHAR *name, UINT32 *length, WCHAR *path )
{
    static const WCHAR folder[] = L"C:\\ProgramData\\Microsoft\\Windows\\AppRepository\\Packages\\";
    PACKAGE_ID *id;
    UINT32 need = 0, len;
    LONG ret;

    TRACE( "%s, %p, %p\n", debugstr_w(name), length, path );
    if (!name || !length) return ERROR_INVALID_PARAMETER;
    if ((ret = PackageIdFromFullName( name, 0, &need, NULL )) != ERROR_INSUFFICIENT_BUFFER)
        return ret ? ret : ERROR_INVALID_PARAMETER;
    if (!(id = HeapAlloc( GetProcessHeap(), 0, need ))) return ERROR_OUTOFMEMORY;
    ret = PackageIdFromFullName( name, 0, &need, (BYTE *)id );
    HeapFree( GetProcessHeap(), 0, id );
    if (ret) return ret;

    len = ARRAY_SIZE(folder) + lstrlenW( name );
    if (*length < len || !path)
    {
        *length = len;
        return ERROR_INSUFFICIENT_BUFFER;
    }
    *length = len;
    lstrcpyW( path, folder );
    lstrcatW( path, name );
    return ERROR_SUCCESS;
}
