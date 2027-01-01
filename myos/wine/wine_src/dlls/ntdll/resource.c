/*
 * PE file resources
 *
 * Copyright 1995 Thomas Sandford
 * Copyright 1996 Martin von Loewis
 * Copyright 2003 Alexandre Julliard
 *
 * Based on the Win16 resource handling code in loader/resource.c
 * Copyright 1993 Robert J. Amstadt
 * Copyright 1995 Alexandre Julliard
 * Copyright 1997 Marcus Meissner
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
#include <stdlib.h>
#include <sys/types.h>

#include "ntstatus.h"
#include "windef.h"
#include "winbase.h"
#include "winnt.h"
#include "winnls.h"
#include "winternl.h"
#include "ntdll_misc.h"
#include "wine/asm.h"
#include "wine/exception.h"
#include "wine/debug.h"
#include "wine/list.h"

WINE_DEFAULT_DEBUG_CHANNEL(resource);

#define IS_INTRESOURCE(x)       (((ULONG_PTR)(x) >> 16) == 0)

/**********************************************************************
 *  is_data_file_module
 *
 * Check if a module handle is for a LOAD_LIBRARY_AS_DATAFILE module.
 */
static inline BOOL is_data_file_module( HMODULE hmod )
{
    return (ULONG_PTR)hmod & 1;
}


/**********************************************************************
 *  push_language
 *
 * push a language in the list of languages to try
 */
static inline int push_language( WORD *list, int pos, WORD lang )
{
    int i;
    for (i = 0; i < pos; i++) if (list[i] == lang) return pos;
    list[pos++] = lang;
    return pos;
}

static BOOL resource_range_ok( const void *root, ULONG root_size, const void *ptr, ULONG size )
{
    const char *base = root;
    const char *p = ptr;
    ULONG_PTR offset;

    if (!root || !ptr || p < base) return FALSE;
    offset = p - base;
    return offset <= root_size && size <= root_size - offset;
}

static const IMAGE_RESOURCE_DIRECTORY_ENTRY *resource_dir_entries( const IMAGE_RESOURCE_DIRECTORY *dir,
                                                                   const void *root, ULONG root_size,
                                                                   ULONG *count )
{
    const IMAGE_RESOURCE_DIRECTORY_ENTRY *entry;
    ULONG total;
    ULONG_PTR offset;

    if (!resource_range_ok( root, root_size, dir, sizeof(*dir) )) return NULL;

    total = dir->NumberOfNamedEntries + dir->NumberOfIdEntries;
    entry = (const IMAGE_RESOURCE_DIRECTORY_ENTRY *)(dir + 1);
    if ((const char *)entry < (const char *)root) return NULL;
    offset = (const char *)entry - (const char *)root;
    if (offset > root_size || total > (root_size - offset) / sizeof(*entry)) return NULL;

    if (count) *count = total;
    return entry;
}

static const IMAGE_RESOURCE_DIRECTORY *resource_entry_target( const IMAGE_RESOURCE_DIRECTORY_ENTRY *entry,
                                                             const void *root, ULONG root_size,
                                                             int want_dir )
{
    ULONG offset;
    ULONG needed;

    if (!entry || !!entry->DataIsDirectory != !!want_dir) return NULL;

    offset = entry->OffsetToDirectory;
    needed = want_dir ? sizeof(IMAGE_RESOURCE_DIRECTORY) : sizeof(IMAGE_RESOURCE_DATA_ENTRY);
    if (offset > root_size || needed > root_size - offset) return NULL;

    return (const IMAGE_RESOURCE_DIRECTORY *)((const char *)root + offset);
}


/**********************************************************************
 *  find_first_entry
 *
 * Find the first suitable entry in a resource directory
 */
static const IMAGE_RESOURCE_DIRECTORY *find_first_entry( const IMAGE_RESOURCE_DIRECTORY *dir,
                                                         const void *root, ULONG root_size, int want_dir )
{
    const IMAGE_RESOURCE_DIRECTORY_ENTRY *entry;
    ULONG count;
    int pos;

    if (!(entry = resource_dir_entries( dir, root, root_size, &count ))) return NULL;
    for (pos = 0; pos < count; pos++)
    {
        const IMAGE_RESOURCE_DIRECTORY *target = resource_entry_target( &entry[pos], root, root_size, want_dir );
        if (target) return target;
    }
    return NULL;
}


/**********************************************************************
 *  find_entry_by_id
 *
 * Find an entry by id in a resource directory
 */
static const IMAGE_RESOURCE_DIRECTORY *find_entry_by_id( const IMAGE_RESOURCE_DIRECTORY *dir,
                                                         WORD id, const void *root, ULONG root_size,
                                                         int want_dir )
{
    const IMAGE_RESOURCE_DIRECTORY_ENTRY *entry;
    int min, max, pos;

    if (!(entry = resource_dir_entries( dir, root, root_size, NULL ))) return NULL;
    min = dir->NumberOfNamedEntries;
    max = min + dir->NumberOfIdEntries - 1;
    while (min <= max)
    {
        pos = (min + max) / 2;
        if (entry[pos].Id == id)
        {
            const IMAGE_RESOURCE_DIRECTORY *target = resource_entry_target( &entry[pos], root, root_size, want_dir );
            if (target)
            {
                TRACE("root %p dir %p id %04x ret %p\n",
                      root, dir, id, target);
                return target;
            }
            break;
        }
        if (entry[pos].Id > id) max = pos - 1;
        else min = pos + 1;
    }
    TRACE("root %p dir %p id %04x not found\n", root, dir, id );
    return NULL;
}


/**********************************************************************
 *  find_entry_by_name
 *
 * Find an entry by name in a resource directory
 */
static const IMAGE_RESOURCE_DIRECTORY *find_entry_by_name( const IMAGE_RESOURCE_DIRECTORY *dir,
                                                           LPCWSTR name, const void *root,
                                                           ULONG root_size, int want_dir )
{
    const IMAGE_RESOURCE_DIRECTORY_ENTRY *entry;
    const IMAGE_RESOURCE_DIR_STRING_U *str;
    int min, max, res, pos, namelen;

    if (IS_INTRESOURCE(name)) return find_entry_by_id( dir, LOWORD(name), root, root_size, want_dir );
    if (!(entry = resource_dir_entries( dir, root, root_size, NULL ))) return NULL;
    namelen = wcslen(name);
    min = 0;
    max = dir->NumberOfNamedEntries - 1;
    while (min <= max)
    {
        ULONG name_offset;
        ULONG name_avail;

        pos = (min + max) / 2;
        if (!entry[pos].NameIsString) return NULL;

        name_offset = entry[pos].NameOffset;
        if (name_offset > root_size || sizeof(WORD) > root_size - name_offset)
        {
            DbgPrint( "[RES-BOUNDS] bad name offset root=%p size=0x%lx dir=%p pos=%d off=0x%lx\n",
                      root, root_size, dir, pos, name_offset );
            return NULL;
        }

        str = (const IMAGE_RESOURCE_DIR_STRING_U *)((const char *)root + name_offset);
        name_avail = root_size - name_offset - sizeof(WORD);
        if (str->Length > name_avail / sizeof(WCHAR))
        {
            DbgPrint( "[RES-BOUNDS] bad name length root=%p size=0x%lx dir=%p pos=%d off=0x%lx len=%u\n",
                      root, root_size, dir, pos, name_offset, str->Length );
            return NULL;
        }

        res = wcsncmp( name, str->NameString, str->Length );
        if (!res && namelen == str->Length)
        {
            const IMAGE_RESOURCE_DIRECTORY *target = resource_entry_target( &entry[pos], root, root_size, want_dir );
            if (target)
            {
                TRACE("root %p dir %p name %s ret %p\n",
                      root, dir, debugstr_w(name), target);
                return target;
            }
            break;
        }
        if (res < 0) max = pos - 1;
        else min = pos + 1;
    }
    TRACE("root %p dir %p name %s not found\n", root, dir, debugstr_w(name) );
    return NULL;
}


/**********************************************************************
 *  find_entry
 *
 * Find a resource entry
 */
static NTSTATUS find_entry( HMODULE hmod, const LDR_RESOURCE_INFO *info,
                            ULONG level, const void **ret, int want_dir )
{
    ULONG size;
    const void *root;
    const IMAGE_RESOURCE_DIRECTORY *resdirptr;
    WORD list[40];  /* list of languages to try */
    int i, pos = 0;

    root = RtlImageDirectoryEntryToData( hmod, TRUE, IMAGE_DIRECTORY_ENTRY_RESOURCE, &size );
    if (!root) return STATUS_RESOURCE_DATA_NOT_FOUND;
    if (size < sizeof(*resdirptr)) return STATUS_RESOURCE_DATA_NOT_FOUND;
    resdirptr = root;

    /* (Until December 2026 the answers were kept for all programs together, in the kernel.  Which language it is depends on the thread that asks: a program
     * set to English was the first to look for the dialog "Open", and from then on everybody had it in English.) */
    if (!level--) goto done;
    if (!(*ret = find_entry_by_name( resdirptr, (LPCWSTR)info->Type, root, size, want_dir || level )))
        return STATUS_RESOURCE_TYPE_NOT_FOUND;
    if (!level--) return STATUS_SUCCESS;

    resdirptr = *ret;
    if (!(*ret = find_entry_by_name( resdirptr, (LPCWSTR)info->Name, root, size, want_dir || level )))
        return STATUS_RESOURCE_NAME_NOT_FOUND;
    if (!level--) return STATUS_SUCCESS;
    if (level) return STATUS_INVALID_PARAMETER;  /* level > 3 */

    /* 1. specified language */
    pos = push_language( list, pos, info->Language );

    if (PRIMARYLANGID(info->Language) != LANG_NEUTRAL)
    {
        /* 2. specified language with neutral sublanguage */
        pos = push_language( list, pos, MAKELANGID( PRIMARYLANGID(info->Language), SUBLANG_NEUTRAL ) );
    }
    else
    {
        /* MyOS: 2. the languages that thread, program, user and system prefer for texts, 3. the thread's locale: only when there is none of them (until
         * December 2026 it came first, and a program that called SetThreadLocale for its numbers got foreign texts).  These rules are those of Windows 11
         * (26200), measured with build/apptest/apps/reslangs.c. */
        LANGID langs[ARRAY_SIZE(list) - 3];
        int count = get_resource_languages( langs, ARRAY_SIZE(langs) );

        for (i = 0; i < count; i++) pos = push_language( list, pos, langs[i] );
        pos = push_language( list, pos, LANGIDFROMLCID(NtCurrentTeb()->CurrentLocale) );
    }

    /* 4. neutral language with neutral sublanguage, also for somebody who wants a certain language: libraries with texts of one language only often have them there */
    pos = push_language( list, pos, MAKELANGID( LANG_NEUTRAL, SUBLANG_NEUTRAL ) );

    resdirptr = *ret;
    for (i = 0; i < pos; i++)
        if ((*ret = find_entry_by_id( resdirptr, list[i], root, size, want_dir ))) return STATUS_SUCCESS;

    /* if no explicitly specified language, return the first entry */
    if (PRIMARYLANGID(info->Language) == LANG_NEUTRAL)
    {
        if ((*ret = find_first_entry( resdirptr, root, size, want_dir ))) return STATUS_SUCCESS;
    }
    return STATUS_RESOURCE_LANG_NOT_FOUND;

done:
    *ret = resdirptr;
    return STATUS_SUCCESS;
}


#define MUI_FIND_NAME( dir, name, root, size, want_dir ) find_entry_by_name( dir, name, root, size, want_dir )
#define MUI_FIND_ID( dir, id, root, size, want_dir ) find_entry_by_id( dir, id, root, size, want_dir )
#define MUI_FIND_FIRST( dir, root, size, want_dir ) find_first_entry( dir, root, size, want_dir )

/**********************************************************************
 *  MyOS (0261): resources in language files.
 *
 * A file whose resource "MUI" number 1 says so keeps its texts in files of their own: FOLDER\de-DE\NAME.dll.mui.  Whoever asks the file for a
 * resource gets it from there.  Windows App SDK, PowerShell and many other programs of Microsoft are built like that.  The rules (which file is
 * asked first, which language, which error) are those of Windows 11 (26200), measured with build/apptest/apps/muifile.c of MyOS.
 */
struct mui_config
{
    DWORD signature;                /* 0xfecdfecd */
    DWORD size;
    DWORD version;                  /* 0x10000 */
    DWORD path_type;
    DWORD file_type;                /* bit 0: the file for all languages, bit 1: a language file */
    DWORD system_attributes;
    DWORD fallback_location;
    BYTE  service_checksum[16];
    BYTE  checksum[16];             /* the same one in all files that belong together */
    DWORD unknown1[2];
    DWORD path_off, path_size;
    DWORD unknown2[2];
    DWORD type_name_off, type_name_size, type_id_off, type_id_size;             /* types that lie in this file */
    DWORD mui_type_name_off, mui_type_name_size, mui_type_id_off, mui_type_id_size; /* and those in the language files */
    DWORD lang_off, lang_size;
    DWORD fallback_lang_off, fallback_lang_size;
};

struct mui_file
{
    struct list entry;
    const void *main;               /* where the file for all languages lies */
    BYTE        checksum[16];
    HMODULE     module;             /* the language file, a view with bit 0 set; NULL: there is none */
    SIZE_T      size;
    WCHAR       lang[LOCALE_NAME_MAX_LENGTH];
};
static struct list mui_files = LIST_INIT( mui_files );
static RTL_CRITICAL_SECTION mui_section;
static RTL_CRITICAL_SECTION_DEBUG mui_critsect_debug =
{
    0, 0, &mui_section,
    { &mui_critsect_debug.ProcessLocksList, &mui_critsect_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": mui_section") }
};
static RTL_CRITICAL_SECTION mui_section = { &mui_critsect_debug, -1, 0, 0, 0, 0 };

static const void *module_base( HMODULE hmod )
{
    return (const void *)((ULONG_PTR)hmod & ~(ULONG_PTR)3);
}
static BOOL mui_range_ok( const struct mui_config *cfg, DWORD off, DWORD size )
{
    return !size || (off >= sizeof(*cfg) && off <= cfg->size && size <= cfg->size - off && !(off & 1));
}

/* the description of a file for all languages (main) or of a language file; NULL: it is none.  Most modules have no named types at all. */
static const struct mui_config *get_mui_config( HMODULE hmod, BOOL main )
{
    const IMAGE_RESOURCE_DIRECTORY *root, *dir;
    const IMAGE_RESOURCE_DATA_ENTRY *entry;
    const struct mui_config *cfg;
    ULONG size;

    if (!(root = RtlImageDirectoryEntryToData( hmod, TRUE, IMAGE_DIRECTORY_ENTRY_RESOURCE, &size ))) return NULL;
    if (size < sizeof(*root) || !root->NumberOfNamedEntries) return NULL;
    if (!(dir = MUI_FIND_NAME( root, L"MUI", root, size, TRUE ))) return NULL;
    if (!(dir = MUI_FIND_ID( dir, 1, root, size, TRUE ))) return NULL;
    if (!(entry = (const IMAGE_RESOURCE_DATA_ENTRY *)MUI_FIND_FIRST( dir, root, size, FALSE ))) return NULL;
    if ((ULONG_PTR)hmod & 1) cfg = RtlImageRvaToVa( RtlImageNtHeader( (HMODULE)module_base( hmod ) ), (HMODULE)module_base( hmod ), entry->OffsetToData, NULL );
    else cfg = (const struct mui_config *)((const char *)module_base( hmod ) + entry->OffsetToData);
    if (!cfg || entry->Size < sizeof(*cfg) || cfg->signature != 0xfecdfecd || cfg->version != 0x10000 || cfg->size < sizeof(*cfg) || cfg->size > entry->Size) return NULL;
    if (!(cfg->file_type & (main ? 1 : 2))) return NULL;
    if (!mui_range_ok( cfg, cfg->type_name_off, cfg->type_name_size ) || !mui_range_ok( cfg, cfg->type_id_off, cfg->type_id_size ) ||
        !mui_range_ok( cfg, cfg->mui_type_name_off, cfg->mui_type_name_size ) || !mui_range_ok( cfg, cfg->mui_type_id_off, cfg->mui_type_id_size ) ||
        !mui_range_ok( cfg, cfg->fallback_lang_off, cfg->fallback_lang_size )) return NULL;
    return cfg;
}

/* is a type in one of the lists of the description */
static BOOL mui_type_listed( const struct mui_config *cfg, const WCHAR *type, BOOL mui )
{
    DWORD name_off = mui ? cfg->mui_type_name_off : cfg->type_name_off, name_size = mui ? cfg->mui_type_name_size : cfg->type_name_size;
    DWORD id_off = mui ? cfg->mui_type_id_off : cfg->type_id_off, id_size = mui ? cfg->mui_type_id_size : cfg->type_id_size, i, len, max;
    const WCHAR *str;

    if (IS_INTRESOURCE( type ))
    {
        for (i = 0; i < id_size / sizeof(DWORD); i++)
            if (((const DWORD UNALIGNED *)((const char *)cfg + id_off))[i] == LOWORD( type )) return TRUE;
        return FALSE;
    }
    str = (const WCHAR *)((const char *)cfg + name_off);
    max = name_size / sizeof(WCHAR);
    len = wcslen( type );
    for (i = 0; i < max && str[i]; )
    {
        DWORD n = 0;
        while (i + n < max && str[i + n]) n++;
        if (n == len && !wcsnicmp( str + i, type, n )) return TRUE;
        i += n + 1;
    }
    return FALSE;
}

/* the NT name of a module's file; the caller frees it */
static BOOL mui_main_path( HMODULE hmod, UNICODE_STRING *path )
{
    LDR_DATA_TABLE_ENTRY *mod;
    MEMORY_SECTION_NAME *name;
    SIZE_T size = sizeof(*name) + 1024 * sizeof(WCHAR), len;
    BOOL ret = FALSE;

    if (!((ULONG_PTR)hmod & 3) && !LdrFindEntryForAddress( hmod, &mod ))
        return RtlDosPathNameToNtPathName_U( mod->FullDllName.Buffer, path, NULL, NULL );
    /* a data file: the memory manager knows its name */
    if (!(name = RtlAllocateHeap( GetProcessHeap(), 0, size + sizeof(WCHAR) ))) return FALSE;
    if (!NtQueryVirtualMemory( GetCurrentProcess(), module_base( hmod ), MemoryMappedFilenameInformation, name, size, &len ) && name->SectionFileName.Length)
    {
        name->SectionFileName.Buffer[name->SectionFileName.Length / sizeof(WCHAR)] = 0;
        ret = RtlCreateUnicodeString( path, name->SectionFileName.Buffer );
    }
    RtlFreeHeap( GetProcessHeap(), 0, name );
    return ret;
}

static BOOL map_language_file( const UNICODE_STRING *path, const BYTE *checksum, HMODULE *module, SIZE_T *view_size )
{
    const struct mui_config *cfg;
    OBJECT_ATTRIBUTES attr;
    HANDLE file, mapping;
    IO_STATUS_BLOCK io;
    SIZE_T size = 0;
    void *view = NULL;
    NTSTATUS status;

    InitializeObjectAttributes( &attr, (UNICODE_STRING *)path, OBJ_CASE_INSENSITIVE, 0, NULL );
    if (NtOpenFile( &file, GENERIC_READ | SYNCHRONIZE, &attr, &io, FILE_SHARE_READ | FILE_SHARE_DELETE, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE )) return FALSE;
    status = NtCreateSection( &mapping, STANDARD_RIGHTS_REQUIRED | SECTION_QUERY | SECTION_MAP_READ, NULL, NULL, PAGE_READONLY, SEC_COMMIT, file );
    NtClose( file );
    if (status) return FALSE;
    status = NtMapViewOfSection( mapping, GetCurrentProcess(), &view, 0, 0, NULL, &size, ViewShare, 0, PAGE_READONLY );
    NtClose( mapping );
    if (status) return FALSE;
    if (RtlImageNtHeader( view ) && (cfg = get_mui_config( (HMODULE)((ULONG_PTR)view | 1), FALSE )) && !memcmp( cfg->checksum, checksum, sizeof(cfg->checksum) ))
    {
        *module = (HMODULE)((ULONG_PTR)view | 1);
        *view_size = size;
        return TRUE;
    }
    NtUnmapViewOfSection( GetCurrentProcess(), view );      /* it belongs to another version */
    return FALSE;
}

/* the file of one language; tried: set when it was looked for just now; with the lock held */
static struct mui_file *get_language_file( HMODULE hmod, const struct mui_config *cfg, const WCHAR *lang, BOOL *tried )
{
    UNICODE_STRING path, name;
    struct mui_file *file;
    WCHAR *end;
    ULONG len;

    if (!lang[0] || wcslen( lang ) >= LOCALE_NAME_MAX_LENGTH || wcspbrk( lang, L"\\/:." )) return NULL;
    LIST_FOR_EACH_ENTRY( file, &mui_files, struct mui_file, entry )
        if (file->main == module_base( hmod ) && !memcmp( file->checksum, cfg->checksum, sizeof(file->checksum) ) && !wcsicmp( file->lang, lang )) return file;

    if (!(file = RtlAllocateHeap( GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*file) ))) return NULL;
    file->main = module_base( hmod );
    memcpy( file->checksum, cfg->checksum, sizeof(file->checksum) );
    wcscpy( file->lang, lang );
    *tried = TRUE;
    if (mui_main_path( hmod, &path ))
    {
        len = path.Length + (wcslen( lang ) + 6) * sizeof(WCHAR);
        if ((end = wcsrchr( path.Buffer, '\\' )) && (name.Buffer = RtlAllocateHeap( GetProcessHeap(), 0, len )))
        {
            *end++ = 0;
            swprintf( name.Buffer, len / sizeof(WCHAR), L"%s\\%s\\%s.mui", path.Buffer, lang, end );
            name.Length = wcslen( name.Buffer ) * sizeof(WCHAR);
            name.MaximumLength = len;
            map_language_file( &name, cfg->checksum, &file->module, &file->size );
            TRACE( "%s: %p\n", debugstr_w(name.Buffer), file->module );
            RtlFreeHeap( GetProcessHeap(), 0, name.Buffer );
        }
        RtlFreeUnicodeString( &path );
    }
    list_add_head( &mui_files, &file->entry );
    return file;
}

/* the language file for a language, or for the languages that thread, program and user prefer */
static NTSTATUS find_language_file( HMODULE hmod, const struct mui_config *cfg, LANGID lang, HMODULE *module )
{
    WCHAR names[40 * 12], *name;
    ULONG count, size = ARRAY_SIZE(names) - LOCALE_NAME_MAX_LENGTH;
    struct mui_file *file;
    BOOL tried = FALSE;

    memset( names, 0, sizeof(names) );
    if (PRIMARYLANGID( lang ) != LANG_NEUTRAL)
    {
        UNICODE_STRING str;

        str.Buffer = names;
        str.MaximumLength = LOCALE_NAME_MAX_LENGTH * sizeof(WCHAR);
        if (RtlLcidToLocaleName( lang, &str, 2 /* names without a country, too */, FALSE )) return STATUS_MUI_FILE_NOT_LOADED;
        name = names + wcslen( names ) + 1;
        if (SUBLANGID( lang ) != SUBLANG_NEUTRAL)
        {
            str.Buffer = name;
            if (RtlLcidToLocaleName( PRIMARYLANGID( lang ), &str, 2, FALSE )) *name = 0;
        }
    }
    else
    {
        if (RtlGetThreadPreferredUILanguages( MUI_LANGUAGE_NAME | MUI_MERGE_SYSTEM_FALLBACK | MUI_MERGE_USER_FALLBACK, &count, names, &size )) names[0] = 0;
        for (name = names; *name; name += wcslen( name ) + 1) ;
        size = cfg->fallback_lang_size / sizeof(WCHAR);
        if (size && size < LOCALE_NAME_MAX_LENGTH) memcpy( name, (const char *)cfg + cfg->fallback_lang_off, size * sizeof(WCHAR) );    /* the maker's choice comes last */
    }

    *module = NULL;
    RtlEnterCriticalSection( &mui_section );
    for (name = names; *name && !*module; name += wcslen( name ) + 1)
        if ((file = get_language_file( hmod, cfg, name, &tried ))) *module = file->module;
    RtlLeaveCriticalSection( &mui_section );
    if (*module) return STATUS_SUCCESS;
    return tried ? STATUS_MUI_FILE_NOT_FOUND : STATUS_MUI_FILE_NOT_LOADED;
}

static NTSTATUS find_mui_entry( HMODULE hmod, const struct mui_config *cfg, const LDR_RESOURCE_INFO *info, const void **ret )
{
    BOOL here = mui_type_listed( cfg, (const WCHAR *)info->Type, FALSE ), there = mui_type_listed( cfg, (const WCHAR *)info->Type, TRUE );
    LDR_RESOURCE_INFO any = *info;
    NTSTATUS status = STATUS_RESOURCE_TYPE_NOT_FOUND;
    HMODULE module;

    if (here && !info->Language && !(status = find_entry( hmod, info, 3, ret, FALSE ))) return STATUS_SUCCESS;
    if (there)
    {
        any.Language = 0;       /* a language file has one language only */
        if (!(status = find_language_file( hmod, cfg, info->Language, &module )) && !(status = find_entry( module, &any, 3, ret, FALSE ))) return STATUS_SUCCESS;
    }
    if (here && info->Language)
    {
        NTSTATUS status2 = find_entry( hmod, info, 3, ret, FALSE );
        if (!status2 || !there) return status2;
    }
    return status;
}

/* the module in which an entry lies that a search in hmod has found */
static HMODULE module_of_entry( HMODULE hmod, const void *entry )
{
    struct mui_file *file;

    if (list_empty( &mui_files )) return hmod;
    RtlEnterCriticalSection( &mui_section );
    LIST_FOR_EACH_ENTRY( file, &mui_files, struct mui_file, entry )
        if (file->module && (ULONG_PTR)entry - (ULONG_PTR)module_base( file->module ) < file->size)
        {
            hmod = file->module;
            break;
        }
    RtlLeaveCriticalSection( &mui_section );
    return hmod;
}

/**********************************************************************
 *	LdrUnloadAlternateResourceModule  (NTDLL.@)
 *
 * The main file goes: its language files, too.
 */
BOOLEAN WINAPI LdrUnloadAlternateResourceModule( HMODULE hmod )
{
    struct mui_file *file, *next;

    if (list_empty( &mui_files )) return TRUE;
    RtlEnterCriticalSection( &mui_section );
    LIST_FOR_EACH_ENTRY_SAFE( file, next, &mui_files, struct mui_file, entry )
    {
        if (file->main != module_base( hmod )) continue;
        list_remove( &file->entry );
        if (file->module) NtUnmapViewOfSection( GetCurrentProcess(), (void *)module_base( file->module ));
        RtlFreeHeap( GetProcessHeap(), 0, file );
    }
    RtlLeaveCriticalSection( &mui_section );
    return TRUE;
}

/* for kernelbase's Enum functions.  which: 0 has the file language files at all, 1 does a type lie in the file itself, 2 in the language files */
BOOL WINAPI myos_mui_listed( HMODULE hmod, const WCHAR *type, ULONG which )
{
    const struct mui_config *cfg;
    BOOL ret = FALSE;

    __TRY
    {
        if ((cfg = get_mui_config( hmod, TRUE ))) ret = !which || mui_type_listed( cfg, type, which == 2 );
    }
    __EXCEPT_PAGE_FAULT
    {
        ret = FALSE;
    }
    __ENDTRY;
    return ret;
}
NTSTATUS WINAPI myos_mui_module( HMODULE hmod, LANGID lang, HMODULE *module )
{
    const struct mui_config *cfg;
    NTSTATUS status = STATUS_RESOURCE_DATA_NOT_FOUND;

    *module = NULL;
    __TRY
    {
        if ((cfg = get_mui_config( hmod, TRUE ))) status = find_language_file( hmod, cfg, lang, module );
    }
    __EXCEPT_PAGE_FAULT
    {
        status = GetExceptionCode();
    }
    __ENDTRY;
    return status;
}
/* the languages there are files for */
ULONG WINAPI myos_mui_languages( HMODULE hmod, LANGID *langs, ULONG max )
{
    const struct mui_config *cfg;
    UNICODE_STRING path;
    OBJECT_ATTRIBUTES attr;
    IO_STATUS_BLOCK io;
    BYTE buffer[4096];
    ULONG count = 0;
    HANDLE dir;
    WCHAR *end;

    if (!myos_mui_listed( hmod, NULL, 0 ) || !(cfg = get_mui_config( hmod, TRUE )) || !mui_main_path( hmod, &path )) return 0;
    if ((end = wcsrchr( path.Buffer, '\\' )))
    {
        end[1] = 0;
        path.Length = (end + 1 - path.Buffer) * sizeof(WCHAR);
        InitializeObjectAttributes( &attr, &path, OBJ_CASE_INSENSITIVE, 0, NULL );
        if (!NtOpenFile( &dir, GENERIC_READ | SYNCHRONIZE, &attr, &io, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_SYNCHRONOUS_IO_NONALERT | FILE_DIRECTORY_FILE ))
        {
            while (!NtQueryDirectoryFile( dir, 0, NULL, NULL, &io, buffer, sizeof(buffer), FileDirectoryInformation, FALSE, NULL, FALSE ))
            {
                FILE_DIRECTORY_INFORMATION *info = (FILE_DIRECTORY_INFORMATION *)buffer;
                for (;;)
                {
                    WCHAR name[LOCALE_NAME_MAX_LENGTH];
                    LCID lcid;

                    if ((info->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) && info->FileNameLength < sizeof(name) && info->FileName[0] != '.')
                    {
                        memcpy( name, info->FileName, info->FileNameLength );
                        name[info->FileNameLength / sizeof(WCHAR)] = 0;
                        if (!RtlLocaleNameToLcid( name, &lcid, 2 ) && count < max)
                        {
                            struct mui_file *file;
                            BOOL tried;

                            RtlEnterCriticalSection( &mui_section );
                            if ((file = get_language_file( hmod, cfg, name, &tried )) && file->module) langs[count++] = LANGIDFROMLCID( lcid );
                            RtlLeaveCriticalSection( &mui_section );
                        }
                    }
                    if (!info->NextEntryOffset) break;
                    info = (FILE_DIRECTORY_INFORMATION *)((BYTE *)info + info->NextEntryOffset);
                }
            }
            NtClose( dir );
        }
    }
    RtlFreeUnicodeString( &path );
    return count;
}


/**********************************************************************
 *	LdrFindResourceDirectory_U  (NTDLL.@)
 */
NTSTATUS WINAPI DECLSPEC_HOTPATCH LdrFindResourceDirectory_U( HMODULE hmod, const LDR_RESOURCE_INFO *info,
                                            ULONG level, const IMAGE_RESOURCE_DIRECTORY **dir )
{
    const void *res;
    NTSTATUS status;

    __TRY
    {
	if (info) TRACE( "module %p type %s name %s lang %04lx level %ld\n",
                     hmod, debugstr_w((LPCWSTR)info->Type),
                     level > 1 ? debugstr_w((LPCWSTR)info->Name) : "",
                     level > 2 ? info->Language : 0, level );

        status = find_entry( hmod, info, level, &res, TRUE );
        if (status == STATUS_SUCCESS) *dir = res;
    }
    __EXCEPT_PAGE_FAULT
    {
        return GetExceptionCode();
    }
    __ENDTRY;
    return status;
}


/**********************************************************************
 *	LdrFindResource_U  (NTDLL.@)
 */
NTSTATUS WINAPI DECLSPEC_HOTPATCH LdrFindResource_U( HMODULE hmod, const LDR_RESOURCE_INFO *info,
                                   ULONG level, const IMAGE_RESOURCE_DATA_ENTRY **entry )
{
    const struct mui_config *cfg = NULL;
    const void *res;
    NTSTATUS status;

    __TRY
    {
	if (info) TRACE( "module %p type %s name %s lang %04lx level %ld\n",
                     hmod, debugstr_w((LPCWSTR)info->Type),
                     level > 1 ? debugstr_w((LPCWSTR)info->Name) : "",
                     level > 2 ? info->Language : 0, level );

        if (info && level == 3) cfg = get_mui_config( hmod, TRUE );     /* MyOS (0261) */
        status = cfg ? find_mui_entry( hmod, cfg, info, &res ) : find_entry( hmod, info, level, &res, FALSE );
        if (status == STATUS_SUCCESS) *entry = res;
    }
    __EXCEPT_PAGE_FAULT
    {
        return GetExceptionCode();
    }
    __ENDTRY;
    return status;
}


/* don't penalize other platforms with stuff needed on i386 for compatibility */
#ifdef __i386__
NTSTATUS WINAPI access_resource( HMODULE hmod, const IMAGE_RESOURCE_DATA_ENTRY *entry,
                                 void **ptr, ULONG *size )
#else
static inline NTSTATUS access_resource( HMODULE hmod, const IMAGE_RESOURCE_DATA_ENTRY *entry,
                                        void **ptr, ULONG *size )
#endif
{
    NTSTATUS status;

    hmod = module_of_entry( hmod, entry );      /* MyOS (0261): it may lie in a language file */
    __TRY
    {
        ULONG dirsize;

        if (!RtlImageDirectoryEntryToData( hmod, TRUE, IMAGE_DIRECTORY_ENTRY_RESOURCE, &dirsize ))
            status = STATUS_RESOURCE_DATA_NOT_FOUND;
        else
        {
            if (ptr)
            {
                BOOL is_data_file = is_data_file_module(hmod);
                hmod = (HMODULE)((ULONG_PTR)hmod & ~3);
                if (is_data_file)
                    *ptr = RtlImageRvaToVa( RtlImageNtHeader(hmod), hmod, entry->OffsetToData, NULL );
                else
                    *ptr = (char *)hmod + entry->OffsetToData;
            }
            if (size) *size = entry->Size;
            status = STATUS_SUCCESS;
        }
    }
    __EXCEPT_PAGE_FAULT
    {
        return GetExceptionCode();
    }
    __ENDTRY;
    return status;
}

/**********************************************************************
 *	LdrAccessResource  (NTDLL.@)
 *
 * NOTE
 * On x86, Shrinker, an executable compressor, depends on the
 * "call access_resource" instruction being there.
 */
#ifdef __i386__
__ASM_STDCALL_FUNC( LdrAccessResource, 16,
    "pushl %ebp\n\t"
    "movl %esp, %ebp\n\t"
    "subl $4,%esp\n\t"
    "pushl 24(%ebp)\n\t"
    "pushl 20(%ebp)\n\t"
    "pushl 16(%ebp)\n\t"
    "pushl 12(%ebp)\n\t"
    "pushl 8(%ebp)\n\t"
    "call " __ASM_STDCALL("access_resource",16) "\n\t"
    "leave\n\t"
    "ret $16"
)
#else
NTSTATUS WINAPI LdrAccessResource( HMODULE hmod, const IMAGE_RESOURCE_DATA_ENTRY *entry,
                                   void **ptr, ULONG *size )
{
    return access_resource( hmod, entry, ptr, size );
}
#endif

/**********************************************************************
 *	RtlFindMessage  (NTDLL.@)
 */
NTSTATUS WINAPI RtlFindMessage( HMODULE hmod, ULONG type, ULONG lang,
                                ULONG msg_id, const MESSAGE_RESOURCE_ENTRY **ret )
{
    const MESSAGE_RESOURCE_DATA *data;
    const MESSAGE_RESOURCE_BLOCK *block;
    const IMAGE_RESOURCE_DATA_ENTRY *rsrc;
    LDR_RESOURCE_INFO info;
    NTSTATUS status;
    void *ptr;
    unsigned int i;

    info.Type     = type;
    info.Name     = 1;
    info.Language = lang;

    if ((status = LdrFindResource_U( hmod, &info, 3, &rsrc )) != STATUS_SUCCESS)
        return status;
    if ((status = LdrAccessResource( hmod, rsrc, &ptr, NULL )) != STATUS_SUCCESS)
        return status;

    data = ptr;
    block = data->Blocks;
    for (i = 0; i < data->NumberOfBlocks; i++, block++)
    {
        if (msg_id >= block->LowId && msg_id <= block->HighId)
        {
            const MESSAGE_RESOURCE_ENTRY *entry;

            entry = (const MESSAGE_RESOURCE_ENTRY *)((const char *)data + block->OffsetToEntries);
            for (i = msg_id - block->LowId; i > 0; i--)
                entry = (const MESSAGE_RESOURCE_ENTRY *)((const char *)entry + entry->Length);
            *ret = entry;
            return STATUS_SUCCESS;
        }
    }
    return STATUS_MESSAGE_NOT_FOUND;
}
