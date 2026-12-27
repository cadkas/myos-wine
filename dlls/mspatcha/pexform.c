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
 *
 * A PA19 patch is an LZX delta against the old file.  When the old file is a 32-bit PE image the
 * patch was made against a prepared copy of it, and the same preparation has to be done before
 * the delta is decoded:
 *
 *  normalization (the checksum in the patch header is the one of the normalized old file)
 *    - the image is rebased to the new file's image base and gets its link time
 *    - bound imports are unbound
 *    - lock prefixes listed in the load configuration are put back
 *    - the header checksum is recomputed (or cleared)
 *
 *  transformation, driven by the "rift table" of the patch header: pairs (old RVA, new RVA) that
 *  say where the parts of the old image ended up in the new one.  Every place that holds an RVA
 *  or a relative displacement is rewritten to the value it should have in the new image, so the
 *  delta finds long matches:
 *    - base relocation targets, and the relocation table itself (rebuilt, sorted by new RVA)
 *    - import and export tables
 *    - resource directory (RVAs of the data entries, offsets of the directory entries, time stamp)
 *    - displacements of relative jumps and calls in executable sections (x86)
 *  A map of "hint" bytes, one per file byte, keeps the passes from touching the same bytes twice.
 *
 * Only PE32 images are prepared; a PE32+ image is patched as plain data.
 */

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "windef.h"
#include "winbase.h"

#include "pexform.h"

#define NO_REBASE       0x00040000   /* PATCH_OPTION_NO_REBASE */
#define NO_BINDFIX      0x00010000   /* PATCH_OPTION_NO_BINDFIX */
#define NO_LOCKFIX      0x00020000   /* PATCH_OPTION_NO_LOCKFIX */
#define NO_CHECKSUM     0x00200000   /* PATCH_OPTION_NO_CHECKSUM */

/* the second flag word of the patch header (PATCH_TRANSFORM_*) */
#define XF_NO_RELOCS    0x0001
#define XF_NO_IMPORTS   0x0002
#define XF_NO_EXPORTS   0x0004
#define XF_NO_RELJMPS   0x0008
#define XF_NO_RELCALLS  0x0010
#define XF_NO_RESOURCE  0x0020
#define XF_NEW_ORDER    0x0300       /* either bit: the newer order of the passes */
#define XF_INFER_RELOCS 0x0200       /* an image without relocation table: guess its fixups */

#define SEC_EXEC        0x20000000   /* IMAGE_SCN_MEM_EXECUTE */

struct image
{
    BYTE  *base;          /* the old file */
    DWORD  size;
    DWORD  nt;            /* file offset of the NT headers */
    BOOL   bad;           /* the image is malformed: the pass in progress gives up */
};

static inline WORD rd16(const struct image *im, DWORD off)
{
    WORD v;
    memcpy(&v, im->base + off, sizeof(v));
    return v;
}
static inline DWORD rd32(const struct image *im, DWORD off)
{
    DWORD v;
    memcpy(&v, im->base + off, sizeof(v));
    return v;
}
static inline void wr16(struct image *im, DWORD off, WORD v) { memcpy(im->base + off, &v, sizeof(v)); }
static inline void wr32(struct image *im, DWORD off, DWORD v) { memcpy(im->base + off, &v, sizeof(v)); }

/* is [off, off + len) inside the file */
static inline BOOL inside(const struct image *im, ULONGLONG off, ULONGLONG len)
{
    return off + len <= im->size;
}

/* header fields, relative to the NT headers of a PE32 image */
#define NT_MACHINE          0x04
#define NT_NUM_SECTIONS     0x06
#define NT_TIMESTAMP        0x08
#define NT_OPT_SIZE         0x14
#define NT_MAGIC            0x18
#define NT_IMAGE_BASE       0x34
#define NT_SIZE_OF_IMAGE    0x50
#define NT_SIZE_OF_HEADERS  0x54
#define NT_CHECKSUM         0x58
#define NT_NUM_DIRS         0x74
#define NT_DIRS             0x78

#define SEC_NAME      0x00
#define SEC_VSIZE     0x08
#define SEC_VA        0x0c
#define SEC_RAWSIZE   0x10
#define SEC_RAWPTR    0x14
#define SEC_FLAGS     0x24
#define SEC_SIZEOF    0x28

static BOOL find_nt_header(struct image *im)
{
    DWORD nt, sec, sec_end, dir_end;

    if (im->size < 0x200) return FALSE;
    if (rd16(im, 0) != 0x5a4d) return FALSE;
    nt = rd32(im, 0x3c);
    if (nt >= im->size) return FALSE;
    if (!inside(im, nt, 0xf8)) return FALSE;
    if (rd32(im, nt) != 0x4550) return FALSE;
    if (rd16(im, nt + NT_MAGIC) != 0x10b) return FALSE;

    sec = nt + 0x18 + rd16(im, nt + NT_OPT_SIZE);
    sec_end = sec + rd16(im, nt + NT_NUM_SECTIONS) * SEC_SIZEOF;
    dir_end = nt + 8 * (rd32(im, nt + NT_NUM_DIRS) + 0xf);
    if (sec <= nt || sec > sec_end || sec_end > im->size) return FALSE;
    if (nt + NT_DIRS > dir_end || dir_end > im->size) return FALSE;
    im->nt = nt;
    return TRUE;
}

static inline DWORD section_table(const struct image *im)
{
    return im->nt + 0x18 + rd16(im, im->nt + NT_OPT_SIZE);
}
static inline DWORD section_count(const struct image *im)
{
    return rd16(im, im->nt + NT_NUM_SECTIONS);
}

/* file offset of an RVA; 0 when no section holds it */
static DWORD rva_to_offset(const struct image *im, DWORD rva)
{
    DWORD i, sec = section_table(im), count = section_count(im);

    if (rva < rd32(im, im->nt + NT_SIZE_OF_HEADERS)) return rva;
    for (i = 0; i < count; i++, sec += SEC_SIZEOF)
    {
        DWORD va = rd32(im, sec + SEC_VA);
        if (rva >= va && rva < va + rd32(im, sec + SEC_RAWSIZE))
            return rd32(im, sec + SEC_RAWPTR) - va + rva;
    }
    return 0;
}

/* the same, 0 also when the offset is outside the file */
static DWORD rva_to_data(const struct image *im, DWORD rva)
{
    DWORD off = rva_to_offset(im, rva);
    return off < im->size ? off : 0;
}

static DWORD dir_rva(const struct image *im, DWORD index, DWORD *size)
{
    if (index >= rd32(im, im->nt + NT_NUM_DIRS)) return 0;
    *size = rd32(im, im->nt + NT_DIRS + 8 * index + 4);
    return rd32(im, im->nt + NT_DIRS + 8 * index);
}

static DWORD dir_offset(const struct image *im, DWORD index, DWORD *size)
{
    DWORD rva = dir_rva(im, index, size);
    return rva ? rva_to_offset(im, rva) : 0;
}

/* file offset of a data directory that lies completely inside the file, else 0 */
static DWORD dir_data(const struct image *im, DWORD index, DWORD *size)
{
    DWORD dsize = 0, off, rva = dir_rva(im, index, &dsize);

    if (!rva) return 0;
    if (!(off = rva_to_data(im, rva))) return 0;
    if (!inside(im, off, dsize)) return 0;
    if (size) *size = dsize;
    return off;
}

/***********************************************************************************
 *  Normalization
 */

static BOOL rebase_image(struct image *im, DWORD new_base)
{
    DWORD delta = new_base - rd32(im, im->nt + NT_IMAGE_BASE);
    DWORD dsize = 0, blk = dir_data(im, 5, &dsize);
    INT remaining;

    if (!blk || !inside(im, blk, 8)) return FALSE;
    wr32(im, im->nt + NT_IMAGE_BASE, new_base);

    for (remaining = dsize; remaining > 0; )
    {
        DWORD blk_size = rd32(im, blk + 4), page, p, n;

        if (blk_size > (DWORD)remaining || blk_size <= 8) break;
        page = rva_to_offset(im, rd32(im, blk));
        p = blk + 8;
        for (n = (blk_size - 8) / 2; n; )
        {
            DWORD entry, target, value;

            n--;
            if (!inside(im, p, 2)) break;
            entry = rd16(im, p);
            target = page + (entry & 0xfff);
            if (target < im->size && inside(im, target, 2))
            {
                switch (entry >> 12)
                {
                case 1:   /* HIGH */
                    value = ((DWORD)rd16(im, target) << 16) + delta;
                    wr16(im, target, value >> 16);
                    break;
                case 2:   /* LOW */
                    wr16(im, target, rd16(im, target) + delta);
                    break;
                case 3:   /* HIGHLOW */
                    if (inside(im, target, 4)) wr32(im, target, rd32(im, target) + delta);
                    break;
                case 4:   /* HIGHADJ: the low half is the next entry */
                    p += 2;
                    n--;
                    if (!inside(im, p, 2)) break;
                    value = ((DWORD)rd16(im, target) << 16) + (SHORT)rd16(im, p) + 0x8000 + delta;
                    wr16(im, target, value >> 16);
                    break;
                }
            }
            p += 2;
        }
        remaining -= blk_size;
        blk += blk_size;
        if (blk > im->size - 8)
        {
            im->bad = TRUE;
            break;
        }
    }
    return TRUE;
}

static BOOL unbind_image(struct image *im)
{
    DWORD dsize = 0, off, i, sec, count;
    BOOL changed = FALSE;

    if ((off = dir_data(im, 11, &dsize)))   /* bound import table */
    {
        memset(im->base + off, 0, dsize);
        wr32(im, im->nt + NT_DIRS + 8 * 11, 0);
        wr32(im, im->nt + NT_DIRS + 8 * 11 + 4, 0);
        changed = TRUE;
    }

    off = dir_data(im, 1, NULL);            /* import descriptors */
    if (off && off <= im->size - 0x14)
    {
        do
        {
            DWORD lookup_rva = rd32(im, off);

            if (!lookup_rva) break;
            if (rd32(im, off + 4))          /* bound: the address table gets the lookup table's entries back */
            {
                DWORD lookup, iat;

                wr32(im, off + 4, 0);
                changed = TRUE;
                lookup = rva_to_data(im, lookup_rva);
                iat = rva_to_data(im, rd32(im, off + 0x10));
                if (lookup && iat)
                {
                    while (inside(im, lookup, 4) && inside(im, iat, 4))
                    {
                        DWORD value = rd32(im, lookup);
                        if (!value) break;
                        wr32(im, iat, value);
                        lookup += 4;
                        iat += 4;
                    }
                }
            }
            if (rd32(im, off + 8))          /* forwarder chain */
            {
                wr32(im, off + 8, 0);
                changed = TRUE;
            }
            off += 0x14;
        } while (off <= im->size - 0x14);
    }

    /* a bound image has a read-only .idata section */
    sec = section_table(im);
    count = section_count(im);
    for (i = 0; i < count; i++, sec += SEC_SIZEOF)
    {
        if ((rd32(im, sec) | 0x20202020) == 0x6164692e && (rd32(im, sec + 4) | 0x20202020) == 0x20206174)
        {
            DWORD flags = rd32(im, sec + SEC_FLAGS);
            if (!(flags & 0x80000000))
            {
                wr32(im, sec + SEC_FLAGS, flags | 0xc0000000);
                return TRUE;
            }
            break;
        }
    }
    return changed;
}

static BOOL restore_lock_prefixes(struct image *im)
{
    DWORD image_base = rd32(im, im->nt + NT_IMAGE_BASE);
    DWORD off, table, va;
    BOOL changed = FALSE;

    if (!(off = dir_data(im, 10, NULL))) return FALSE;      /* load configuration */
    if (!inside(im, off, 0x24)) return FALSE;
    if (!(va = rd32(im, off + 0x20))) return FALSE;         /* LockPrefixTable */
    if (va < image_base)
    {
        im->bad = TRUE;
        return FALSE;
    }
    if (!(table = rva_to_data(im, va - image_base))) return FALSE;

    for (;;)
    {
        DWORD target;

        if (table > im->size - 4)
        {
            im->bad = TRUE;
            break;
        }
        if (!(va = rd32(im, table))) break;
        if (va < image_base)
        {
            im->bad = TRUE;
            break;
        }
        if ((target = rva_to_data(im, va - image_base)) && im->base[target] != 0xf0)
        {
            im->base[target] = 0xf0;
            changed = TRUE;
        }
        table += 4;
    }
    return changed;
}

static WORD image_checksum(const struct image *im)
{
    DWORD sum = 0, words = im->size / 2, pos = 0;

    while (words)
    {
        DWORD chunk = min(words, 0x10000), part = 0;
        words -= chunk;
        for (; chunk; chunk--, pos += 2) part += rd16(im, pos);
        sum += (part & 0xffff) + (part >> 16);
    }
    if (im->size & 1) sum += im->base[pos];
    sum = (sum >> 16) + (sum & 0xffff);
    return (sum >> 16) + sum;
}

BOOL pe_is_32bit_image(const BYTE *file, DWORD size)
{
    struct image im = { (BYTE *)file, size };
    return find_nt_header(&im);
}

BOOL pe_normalize_old_file(BYTE *file, DWORD size, DWORD option_flags, DWORD new_image_base, DWORD new_timestamp)
{
    struct image im = { file, size };
    BOOL changed = FALSE;

    if (!find_nt_header(&im)) return TRUE;

    if (!(option_flags & NO_REBASE))
    {
        if (new_timestamp && rd32(&im, im.nt + NT_TIMESTAMP) != new_timestamp)
        {
            wr32(&im, im.nt + NT_TIMESTAMP, new_timestamp);
            changed = TRUE;
        }
        if (new_image_base && rd32(&im, im.nt + NT_IMAGE_BASE) != new_image_base)
            changed |= rebase_image(&im, new_image_base);
        if (im.bad) return FALSE;
    }
    if (!(option_flags & NO_BINDFIX)) changed |= unbind_image(&im);
    if (!(option_flags & NO_LOCKFIX)) changed |= restore_lock_prefixes(&im);
    if (im.bad) return FALSE;

    if (option_flags & NO_CHECKSUM)
        wr32(&im, im.nt + NT_CHECKSUM, 0);
    else if (changed)
    {
        wr32(&im, im.nt + NT_CHECKSUM, 0);
        wr32(&im, im.nt + NT_CHECKSUM, image_checksum(&im) + size);
    }
    return TRUE;
}

/***********************************************************************************
 *  Transformation
 */

static DWORD rift(const struct pe_rift_table *table, DWORD rva)
{
    DWORD lo = 0, hi = table->count;

    while (lo < hi)
    {
        DWORD mid = (lo + hi) / 2;
        if (table->entries[mid].old_rva < rva) lo = mid + 1;
        else if (table->entries[mid].old_rva > rva) hi = mid;
        else
        {
            lo = mid + 1;
            break;
        }
    }
    if (!lo) return rva;
    return table->entries[lo - 1].new_rva - table->entries[lo - 1].old_rva + rva;
}

/* hint bytes: bit 0 = not code or already handled, bit 1 = table data */
static void hint_fill(const struct image *im, BYTE *hint, DWORD off, DWORD len, BYTE value)
{
    if (off < im->size) memset(hint + off, value, min(len, im->size - off));
}

static void mark_non_code(struct image *im, BYTE *hint, BOOL also_dirs_at_start)
{
    DWORD i, sec = section_table(im), count = section_count(im), headers;

    for (i = 0; i < count; i++, sec += SEC_SIZEOF)
        if (!(rd32(im, sec + SEC_FLAGS) & SEC_EXEC))
            hint_fill(im, hint, rd32(im, sec + SEC_RAWPTR), rd32(im, sec + SEC_RAWSIZE), 1);

    headers = rd32(im, im->nt + NT_SIZE_OF_HEADERS);
    if (headers > im->size)
    {
        headers = im->size;
        wr32(im, im->nt + NT_SIZE_OF_HEADERS, headers);
    }
    memset(hint, 3, headers);

    for (i = 0; i < 16; i++)
    {
        DWORD rva = rd32(im, im->nt + NT_DIRS + 8 * i), size = rd32(im, im->nt + NT_DIRS + 8 * i + 4), off;

        if (!rva || !size) continue;
        off = rva_to_offset(im, rva);
        if (!off && !also_dirs_at_start) continue;
        hint_fill(im, hint, off, size, 3);
    }
}

struct fixup
{
    DWORD rva;
    BYTE  type;
    BYTE  pad;
    WORD  high_adj;
};

/* the order of fixups with the same new RVA depends on this very partition scheme */
static void sort_fixups(struct fixup *first, struct fixup *last)
{
    for (;;)
    {
        struct fixup *lo = first, *hi = last, *pivot = first + (last - first) / 2, tmp;
        DWORD key = pivot->rva;

        do
        {
            while (lo <= hi && lo->rva <= key) lo++;
            while (hi >= lo && hi->rva >= key) hi--;
            if (lo >= hi) break;
            tmp = *lo; *lo = *hi; *hi = tmp;
            lo++;
            hi--;
        } while (lo <= hi);

        if (lo < pivot)
        {
            tmp = *lo; *lo = *pivot; *pivot = tmp;
            pivot = lo;
        }
        else if (hi > pivot)
        {
            tmp = *hi; *hi = *pivot; *pivot = tmp;
            pivot = hi;
        }
        if (first < pivot - 1) sort_fixups(first, pivot - 1);
        first = pivot + 1;
        if (first >= last) break;
    }
}

/* an image without relocation table: every dword that looks like an address inside the image */
static void transform_addresses_without_relocs(struct image *im, const struct pe_rift_table *table, BYTE *hint)
{
    DWORD image_base = rd32(im, im->nt + NT_IMAGE_BASE), sec = section_table(im);
    DWORD lo = image_base + rd32(im, sec + SEC_VA);
    DWORD hi = image_base + rd32(im, im->nt + NT_SIZE_OF_IMAGE);
    DWORD off = rd32(im, sec + SEC_RAWPTR);

    if (rd16(im, im->nt + NT_MACHINE) != 0x14c) return;
    if (im->size < 4) return;
    while (off < im->size - 4)
    {
        DWORD value = rd32(im, off);
        if (value >= lo && value < hi)
        {
            DWORD h, target = value - image_base, moved = rift(table, target);

            memcpy(&h, hint + off, 4);
            h |= 0x01010101;
            memcpy(hint + off, &h, 4);
            if (moved != target) wr32(im, off, image_base + moved);
            off += 3;
        }
        off++;
    }
}

static BOOL transform_relocations(struct image *im, const struct pe_rift_table *table, BYTE *hint)
{
    DWORD image_base = rd32(im, im->nt + NT_IMAGE_BASE);
    DWORD dsize = 0, dir = dir_offset(im, 5, &dsize), blk, count = 0, i, sec, sec_count, out, index;
    struct fixup *fixups;
    INT remaining, avail;

    if (!dir || !inside(im, dir, dsize))
    {
        transform_addresses_without_relocs(im, table, hint);
        return TRUE;
    }
    memset(hint + dir, 3, dsize);
    if (!(fixups = calloc(dsize / 2 + 1, sizeof(*fixups)))) return FALSE;

    blk = dir;
    for (remaining = dsize; remaining > 0; )
    {
        DWORD blk_size, page, page_rva, p, n;

        if (blk > im->size - 8) goto bad;
        blk_size = rd32(im, blk + 4);
        if (blk_size > (DWORD)remaining || blk_size <= 8) break;
        page_rva = rd32(im, blk);
        page = rva_to_offset(im, page_rva);
        p = blk + 8;
        for (n = (blk_size - 8) / 2; n; n--, p += 2)
        {
            DWORD entry, type, target;

            if (p > im->size - 2) goto bad;
            entry = rd16(im, p);
            if (!(type = (entry >> 12) & 0xff)) continue;
            target = page + (entry & 0xfff);
            fixups[count].rva = rift(table, page_rva + (entry & 0xfff));
            fixups[count].type = type;
            switch (type)
            {
            case 3:
                if (inside(im, target, 4))
                {
                    DWORD h, value = rd32(im, target) - image_base, moved = rift(table, value);

                    memcpy(&h, hint + target, 4);
                    h |= 0x01010101;
                    memcpy(hint + target, &h, 4);
                    if (moved != value) wr32(im, target, image_base + moved);
                }
                break;
            case 4:
                if (target < im->size - 2)
                {
                    hint[target] |= 1;
                    hint[target + 1] |= 1;
                }
                p += 2;
                n--;
                if (inside(im, p, 2)) fixups[count].high_adj = rd16(im, p);
                if (!n)
                {
                    count++;
                    goto block_done;
                }
                break;
            case 1:
            case 2:
                if (target < im->size - 2)
                {
                    hint[target] |= 1;
                    hint[target + 1] |= 1;
                }
                break;
            }
            count++;
        }
    block_done:
        remaining -= blk_size;
        blk += blk_size;
    }

    if (count > 1) sort_fixups(fixups, fixups + count - 1);

    /* the table is written again from the start of the old one, as far as its section has room */
    avail = dsize;
    sec = section_table(im);
    sec_count = section_count(im);
    for (i = 0; i < sec_count; i++, sec += SEC_SIZEOF)
    {
        DWORD raw = rd32(im, sec + SEC_RAWPTR), raw_end = raw + rd32(im, sec + SEC_RAWSIZE);

        if ((rd32(im, sec) | 0x20202020) != 0x6c65722e || (rd32(im, sec + 4) | 0x20202020) != 0x2020636f) continue;
        if (dir < raw || dir >= raw_end) continue;
        if (raw_end > im->size) raw_end = im->size;
        avail = raw_end > dir ? raw_end - dir : 0;
    }
    avail &= ~1;

    out = dir;
    index = 0;
    while (avail > 8 && index < count)
    {
        DWORD page_rva = fixups[index].rva & ~0xfff, p = out + 8;

        wr32(im, out, page_rva);
        avail -= 8;
        while (avail > 0 && index < count && (fixups[index].rva & ~0xfff) == page_rva)
        {
            wr16(im, p, (fixups[index].type << 12) | (fixups[index].rva & 0xfff));
            p += 2;
            avail -= 2;
            index++;
        }
        if (avail > 0 && (p & 2))
        {
            wr16(im, p, 0);
            p += 2;
            avail -= 2;
        }
        wr32(im, out + 4, p - out);
        out = p;
    }
    free(fixups);
    return TRUE;

bad:
    free(fixups);
    im->bad = TRUE;
    return FALSE;
}

/* the newer way for an image without relocation table */
static void infer_relocations(struct image *im, const struct pe_rift_table *table, BYTE *hint)
{
    DWORD image_base = rd32(im, im->nt + NT_IMAGE_BASE);
    DWORD hi = image_base + rd32(im, im->nt + NT_SIZE_OF_IMAGE);
    DWORD off = rd32(im, im->nt + NT_SIZE_OF_HEADERS);

    if (im->size < 4) return;
    while (off < im->size - 4)
    {
        DWORD value = rd32(im, off), h;

        if (value > image_base && value < hi)
        {
            memcpy(&h, hint + off, 4);
            if (!(h & 0x02020202))
            {
                DWORD target = value - image_base, moved = rift(table, target);

                h |= 0x01010101;
                memcpy(hint + off, &h, 4);
                if (moved != target) wr32(im, off, image_base + moved);
                off += 4;
                continue;
            }
        }
        off++;
    }
}

static void rift_array(struct image *im, const struct pe_rift_table *table, DWORD off, DWORD count)
{
    for (; count && inside(im, off, 4); count--, off += 4) wr32(im, off, rift(table, rd32(im, off)));
}

static void transform_exports(struct image *im, const struct pe_rift_table *table, BYTE *hint)
{
    DWORD dsize = 0, dir = dir_offset(im, 0, &dsize), count, off;

    if (!dir || !inside(im, dir, dsize)) return;
    if (!inside(im, dir, 0x28)) return;
    memset(hint + dir, 3, dsize);

    count = rd32(im, dir + 0x14);                       /* functions */
    off = rva_to_offset(im, rd32(im, dir + 0x1c));
    if (inside(im, off, (ULONGLONG)count * 4)) memset(hint + off, 3, count * 4);
    rift_array(im, table, off, count);

    count = rd32(im, dir + 0x18);                       /* names */
    off = rva_to_offset(im, rd32(im, dir + 0x20));
    if (inside(im, off, (ULONGLONG)count * 4)) memset(hint + off, 3, count * 4);
    rift_array(im, table, off, count);

    off = rva_to_offset(im, rd32(im, dir + 0x24));      /* ordinals */
    if (inside(im, off, (ULONGLONG)count * 2)) memset(hint + off, 3, count * 2);

    wr32(im, dir + 0x0c, rift(table, rd32(im, dir + 0x0c)));
    wr32(im, dir + 0x1c, rift(table, rd32(im, dir + 0x1c)));
    wr32(im, dir + 0x20, rift(table, rd32(im, dir + 0x20)));
    wr32(im, dir + 0x24, rift(table, rd32(im, dir + 0x24)));
}

/* one array of import thunks: the hint/name entries it refers to are table data, their RVAs move */
static BOOL transform_thunks(struct image *im, const struct pe_rift_table *table, BYTE *hint, DWORD rva)
{
    DWORD start = rva_to_offset(im, rva), p = start;

    while (inside(im, p, 4))
    {
        DWORD value = rd32(im, p);

        if (!value) break;
        if (!(value & 0x80000000))
        {
            DWORD name = rva_to_offset(im, value), len;

            if (name > im->size - 4 || name + 2 >= im->size) return FALSE;
            for (len = 0; name + 2 + len < im->size && im->base[name + 2 + len]; len++) ;
            if (name + 2 + len >= im->size) return FALSE;       /* not terminated */
            if (inside(im, name, (ULONGLONG)len + 3)) memset(hint + name, 3, len + 3);
            wr32(im, p, rift(table, value));
        }
        p += 4;
    }
    if (inside(im, start, p - start)) memset(hint + start, 3, p - start);
    return TRUE;
}

static void transform_imports(struct image *im, const struct pe_rift_table *table, BYTE *hint)
{
    DWORD dsize = 0, off = dir_offset(im, 1, &dsize);

    if (!off || !inside(im, off, dsize)) return;
    memset(hint + off, 3, dsize);

    for (; inside(im, off, 0x14); off += 0x14)
    {
        if (!rd32(im, off)) break;
        if (!rd32(im, off + 4))
        {
            if (!transform_thunks(im, table, hint, rd32(im, off)) ||
                !transform_thunks(im, table, hint, rd32(im, off + 0x10)))
            {
                im->bad = TRUE;
                return;
            }
        }
        wr32(im, off + 0x0c, rift(table, rd32(im, off + 0x0c)));
        wr32(im, off, rift(table, rd32(im, off)));
        wr32(im, off + 0x10, rift(table, rd32(im, off + 0x10)));
    }
}

static BOOL hint_free(const BYTE *hint, DWORD off, DWORD len)
{
    while (len--) if (hint[off++] & 1) return FALSE;
    return TRUE;
}

/* near jumps (E9 rel32, 0F 8x rel32): the displacement between the moved ends; one that fits into
 * a byte becomes the short form */
static void transform_relative_jumps(struct image *im, const struct pe_rift_table *table, const BYTE *hint)
{
    DWORD image_size = rd32(im, im->nt + NT_SIZE_OF_IMAGE);
    DWORD i, sec = section_table(im), count = section_count(im);

    if (rd16(im, im->nt + NT_MACHINE) != 0x14c) return;
    for (i = 0; i < count; i++, sec += SEC_SIZEOF)
    {
        DWORD len, va, raw, p, limit;

        if (!(rd32(im, sec + SEC_FLAGS) & SEC_EXEC)) continue;
        len = min(rd32(im, sec + SEC_VSIZE), rd32(im, sec + SEC_RAWSIZE));
        va = rd32(im, sec + SEC_VA);
        raw = rd32(im, sec + SEC_RAWPTR);
        if (raw >= im->size || !inside(im, raw, len) || len < 5) continue;
        limit = raw + len - 5;

        for (p = raw; p < limit; p++)
        {
            BYTE op = im->base[p];
            DWORD source, target, moved_source, moved_target, at;
            INT disp, moved;

            if (op == 0x0f)
            {
                op = im->base[p + 1];
                if ((op & 0xf0) != 0x80) continue;
                p++;
                if (p >= limit) continue;
                if (hint[p - 1] & 1) continue;
            }
            else if (op != 0xe9) continue;

            if (!hint_free(hint, p, 5)) continue;
            disp = rd32(im, p + 1);
            if (disp >= -0x80 && disp <= 0x7f) continue;
            source = va + (p - raw) + 5;
            target = source + disp;
            if (target >= image_size) continue;
            at = rva_to_offset(im, target);
            if (at < im->size && (hint[at] & 1)) continue;

            moved_source = rift(table, source);
            moved_target = rift(table, target);
            moved = moved_target - moved_source;
            if ((DWORD)(moved + 0x80) <= 0xff)
            {
                if (im->base[p] == 0xe9)
                {
                    im->base[p] = 0xeb;
                    im->base[p + 1] = moved;
                }
                else
                {
                    im->base[p - 1] = (im->base[p] & 0x0f) | 0x70;
                    im->base[p] = moved;
                }
            }
            else if (moved != disp) wr32(im, p + 1, moved);
            p += 4;
        }
    }
}

static void transform_relative_calls(struct image *im, const struct pe_rift_table *table, const BYTE *hint)
{
    DWORD image_size = rd32(im, im->nt + NT_SIZE_OF_IMAGE);
    DWORD i, sec = section_table(im), count = section_count(im);

    if (rd16(im, im->nt + NT_MACHINE) != 0x14c) return;
    for (i = 0; i < count; i++, sec += SEC_SIZEOF)
    {
        DWORD len, va, raw, p, limit;

        if (!(rd32(im, sec + SEC_FLAGS) & SEC_EXEC)) continue;
        len = min(rd32(im, sec + SEC_VSIZE), rd32(im, sec + SEC_RAWSIZE));
        va = rd32(im, sec + SEC_VA);
        raw = rd32(im, sec + SEC_RAWPTR);
        if (raw >= im->size || !inside(im, raw, len) || len < 5) continue;
        limit = raw + len - 5;

        for (p = raw; p < limit; p++)
        {
            DWORD source, target, at;
            INT disp, moved;

            if (im->base[p] != 0xe8) continue;
            if (!hint_free(hint, p, 5)) continue;
            disp = rd32(im, p + 1);
            source = va + (p - raw) + 5;
            target = source + disp;
            if (target >= image_size) continue;
            at = rva_to_offset(im, target);
            if (at < im->size && (hint[at] & 1)) continue;

            moved = rift(table, target) - rift(table, source);
            if (moved != disp) wr32(im, p + 1, moved);
            p += 4;
        }
    }
}

struct resources
{
    struct image *im;
    const struct pe_rift_table *table;
    DWORD start;           /* file offset of the resource directory */
    DWORD end;             /* end of the directory data, at most the end of the file */
    DWORD dir_size;
    DWORD used;            /* directory bytes walked so far */
    DWORD timestamp;
    DWORD rva;             /* of the directory, old and moved */
    DWORD moved_rva;
};

/* an offset inside the resource directory (bit 31 is a flag and stays) */
static void move_resource_offset(struct resources *res, DWORD at)
{
    DWORD value = rd32(res->im, at), offset = value & 0x7fffffff;
    DWORD moved = rift(res->table, res->rva + offset) - res->moved_rva;

    if (moved != offset) wr32(res->im, at, value ^ ((value ^ moved) & 0x7fffffff));
}

static void move_resource_data(struct resources *res, DWORD entry)
{
    DWORD old = rd32(res->im, entry), moved = rift(res->table, old);
    if (moved != old) wr32(res->im, entry, moved);
}

/* the way patches without the second flag word expect it */
static void transform_resource_dir_compat(struct resources *res, DWORD dir)
{
    struct image *im = res->im;
    DWORD entry = dir + 0x10, count;

    if (dir >= res->end || entry >= res->end) return;
    res->used += 0x10;
    if (res->used > res->dir_size) return;
    if (rd32(im, dir + 4) != res->timestamp) wr32(im, dir + 4, res->timestamp);

    for (count = rd16(im, dir + 0x0c) + rd16(im, dir + 0x0e); count; count--, entry += 8)
    {
        DWORD offset;

        if (res->end < 8 || entry >= res->end - 8) return;
        offset = rd32(im, entry + 4);
        if (offset & 0x80000000)
            transform_resource_dir_compat(res, res->start + (offset & 0x7fffffff));
        else
        {
            DWORD data = res->start + offset;
            if (data > res->start && res->end >= 0x10 && data < res->end - 0x10)
            {
                res->used += rd32(im, data + 4);
                if (res->used > res->dir_size) return;
                move_resource_data(res, data);
            }
        }
        move_resource_offset(res, entry + 4);
        if (rd32(im, entry) & 0x80000000) move_resource_offset(res, entry);
        res->used += 8;
        if (res->used > res->dir_size) return;
    }
}

static BOOL transform_resource_dir(struct resources *res, DWORD dir)
{
    struct image *im = res->im;
    DWORD entry = dir + 0x10, count;

    if (dir < res->start || entry > res->end) return FALSE;
    res->used += 0x10;
    if (res->used > res->dir_size) return FALSE;
    if (rd32(im, dir + 4) != res->timestamp) wr32(im, dir + 4, res->timestamp);

    for (count = rd16(im, dir + 0x0c) + rd16(im, dir + 0x0e); count; count--, entry += 8)
    {
        DWORD offset;

        if (entry + 8 > res->end) return FALSE;
        res->used += 8;
        if (res->used > res->dir_size) return FALSE;
        offset = rd32(im, entry + 4);
        if (offset & 0x80000000)
        {
            offset &= 0x7fffffff;
            if (res->dir_size >= 0x10 && offset <= res->dir_size - 0x10)
            {
                transform_resource_dir(res, res->start + offset);
                if (res->used > res->dir_size) return FALSE;
            }
        }
        else
        {
            DWORD data = res->start + offset;
            if (data >= res->start && data + 0x10 <= res->end) move_resource_data(res, data);
        }
        move_resource_offset(res, entry + 4);
        if (rd32(im, entry) & 0x80000000) move_resource_offset(res, entry);
    }
    return TRUE;
}

static void transform_resources(struct image *im, const struct pe_rift_table *table, DWORD timestamp, BOOL compat)
{
    struct resources res = { im, table };
    DWORD dsize = 0, unused;

    if (!(res.start = dir_data(im, 2, &dsize)) || dsize < 0x10) return;
    res.dir_size = dsize;
    res.end = min(res.start + dsize, im->size);
    res.timestamp = timestamp;
    res.rva = dir_rva(im, 2, &unused);
    res.moved_rva = rift(table, res.rva);
    if (compat) transform_resource_dir_compat(&res, res.start);
    else transform_resource_dir(&res, res.start);
}

BOOL pe_transform_old_file(BYTE *file, DWORD size, DWORD transform_flags, DWORD new_resource_time,
                           const struct pe_rift_table *table)
{
    struct image im = { file, size };
    BYTE *hint;

    if (!find_nt_header(&im)) return TRUE;
    if (!(hint = calloc(1, size + 8))) return FALSE;

    if (transform_flags & XF_NEW_ORDER)
    {
        mark_non_code(&im, hint, FALSE);
        if (!(transform_flags & XF_NO_IMPORTS)) transform_imports(&im, table, hint);
        if (!im.bad && !(transform_flags & XF_NO_EXPORTS)) transform_exports(&im, table, hint);
        if (!im.bad && !(transform_flags & XF_NO_RESOURCE)) transform_resources(&im, table, new_resource_time, FALSE);
        if (!im.bad && !(transform_flags & XF_NO_RELOCS))
        {
            DWORD dsize = 0, dir = 0;

            if (transform_flags & XF_INFER_RELOCS) dir = dir_offset(&im, 5, &dsize);
            if ((transform_flags & XF_INFER_RELOCS) && (!dir || !inside(&im, dir, dsize)))
            {
                if (rd16(&im, im.nt + NT_MACHINE) == 0x14c) infer_relocations(&im, table, hint);
            }
            else transform_relocations(&im, table, hint);
        }
        if (!im.bad && !(transform_flags & XF_NO_RELJMPS)) transform_relative_jumps(&im, table, hint);
        if (!im.bad && !(transform_flags & XF_NO_RELCALLS)) transform_relative_calls(&im, table, hint);
    }
    else
    {
        mark_non_code(&im, hint, TRUE);
        if (!(transform_flags & XF_NO_RELOCS)) transform_relocations(&im, table, hint);
        if (!im.bad && !(transform_flags & XF_NO_IMPORTS)) transform_imports(&im, table, hint);
        if (!im.bad && !(transform_flags & XF_NO_EXPORTS)) transform_exports(&im, table, hint);
        if (!im.bad && !(transform_flags & XF_NO_RELJMPS)) transform_relative_jumps(&im, table, hint);
        if (!im.bad && !(transform_flags & XF_NO_RELCALLS)) transform_relative_calls(&im, table, hint);
        if (!im.bad && !(transform_flags & XF_NO_RESOURCE)) transform_resources(&im, table, new_resource_time, TRUE);
    }
    free(hint);
    return !im.bad;
}
