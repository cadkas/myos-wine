/*
 * PatchAPI: preparation of a 32-bit PE old file for delta decoding
 *
 * Copyright 2026 MyOS project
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

struct pe_rift_entry
{
    DWORD old_rva;
    DWORD new_rva;
};

/* where the parts of the old image are in the new one, sorted by old_rva */
struct pe_rift_table
{
    DWORD count;
    struct pe_rift_entry *entries;
};

BOOL pe_is_32bit_image(const BYTE *file, DWORD size);
BOOL pe_normalize_old_file(BYTE *file, DWORD size, DWORD option_flags, DWORD new_image_base, DWORD new_timestamp);
BOOL pe_transform_old_file(BYTE *file, DWORD size, DWORD transform_flags, DWORD new_resource_time,
                           const struct pe_rift_table *table);
