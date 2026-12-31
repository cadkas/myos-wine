/*
 * What files tell about themselves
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

/* MyOS (0292): the property store of a shell item: name, kind, size and dates of a file, the size of a picture, what a camera wrote into a
 * photo (EXIF).  Answers of Windows 11: build/apptest/apps/shprops.cpp. */

#define COBJMACROS

#include <stdarg.h>
#include <stdio.h>
#include <math.h>
#include "windef.h"
#include "winbase.h"
#include "winreg.h"
#include "wingdi.h"
#include "winuser.h"
#include "shlobj.h"
#include "shlwapi.h"
#include "propvarutil.h"
#include "shell32_main.h"
#include "initguid.h"
#include "propkey.h"
#include "wincodec.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(shell);

DEFINE_PROPERTYKEY(PKEY_IsFolder, 0x09329b74,0x40a3,0x4c68,0xbf,0x07,0xaf,0x9a,0x57,0x2f,0x60,0x7c,100);

struct photo
{
    UINT width, height, bits, rating;
    WORD turn, iso;
    double dpi_x, dpi_y, fnumber, seconds, length;
    WCHAR maker[100], model[100], title[300], day[24];
};

struct file_store
{
    IPropertyStore IPropertyStore_iface;
    IPropertyStoreCapabilities IPropertyStoreCapabilities_iface;
    LONG ref;
    IShellItem2 *item;
    WCHAR *path;                                /* NULL: not a file */
    BOOL folder, have_photo;
    WIN32_FILE_ATTRIBUTE_DATA data;
    struct photo photo;
};

static inline struct file_store *impl_from_IPropertyStore(IPropertyStore *iface)
{
    return CONTAINING_RECORD(iface, struct file_store, IPropertyStore_iface);
}

static inline struct file_store *impl_from_IPropertyStoreCapabilities(IPropertyStoreCapabilities *iface)
{
    return CONTAINING_RECORD(iface, struct file_store, IPropertyStoreCapabilities_iface);
}

/* ---- EXIF: folders of numbered entries, as in a TIFF */

struct tiff
{
    const BYTE *b;
    DWORD size;
    BOOL big;
};

static UINT tiff_u16(const struct tiff *t, DWORD at)
{
    if (at + 2 > t->size) return 0;
    return t->big ? t->b[at] << 8 | t->b[at + 1] : t->b[at + 1] << 8 | t->b[at];
}

static UINT tiff_u32(const struct tiff *t, DWORD at)
{
    return t->big ? tiff_u16(t, at) << 16 | tiff_u16(t, at + 2) : tiff_u16(t, at + 2) << 16 | tiff_u16(t, at);
}

static double tiff_fraction(const struct tiff *t, DWORD at)
{
    UINT d = tiff_u32(t, at + 4);

    return d ? (double)tiff_u32(t, at) / d : 0.0;
}

static void tiff_text(const struct tiff *t, DWORD at, DWORD count, WCHAR *out, DWORD cap)
{
    DWORD i;

    for (i = 0; i < count && i + 1 < cap && t->b[at + i]; ++i) out[i] = t->b[at + i];
    while (i && out[i - 1] == ' ') --i;
    out[i] = 0;
}

static void tiff_folder(const struct tiff *t, DWORD at, unsigned int depth, struct photo *p)
{
    static const BYTE sizes[] = {0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8};
    DWORD count = tiff_u16(t, at), i, j, entry, type, n, v;

    if (!at || depth > 3) return;
    for (i = 0; i < count && i < 500; ++i)
    {
        entry = at + 2 + i * 12;
        if (entry + 12 > t->size) return;
        type = tiff_u16(t, entry + 2);
        n = tiff_u32(t, entry + 4);
        if (!type || type >= ARRAY_SIZE(sizes) || n > t->size) continue;
        v = n * sizes[type] <= 4 ? entry + 8 : tiff_u32(t, entry + 8);
        if (v >= t->size || n * sizes[type] > t->size - v) continue;
        switch (tiff_u16(t, entry))
        {
        case 0x010e: tiff_text(t, v, n, p->title, ARRAY_SIZE(p->title)); break;
        case 0x010f: tiff_text(t, v, n, p->maker, ARRAY_SIZE(p->maker)); break;
        case 0x0110: tiff_text(t, v, n, p->model, ARRAY_SIZE(p->model)); break;
        case 0x0112: p->turn = tiff_u16(t, v); break;
        case 0x4749: p->rating = tiff_u16(t, v); break;
        case 0x8769: tiff_folder(t, tiff_u32(t, v), depth + 1, p); break;
        case 0x829a: p->seconds = tiff_fraction(t, v); break;
        case 0x829d: p->fnumber = tiff_fraction(t, v); break;
        case 0x8827: p->iso = tiff_u16(t, v); break;
        case 0x9003: tiff_text(t, v, n, p->day, ARRAY_SIZE(p->day)); break;
        case 0x920a: p->length = tiff_fraction(t, v); break;
        case 0x9c9b:                            /* the title Windows writes */
            for (j = 0; j < min(n / 2, ARRAY_SIZE(p->title) - 1); ++j) p->title[j] = t->b[v + j * 2] | t->b[v + j * 2 + 1] << 8;
            p->title[j] = 0;
            break;
        }
    }
}

static void read_exif(const WCHAR *path, struct photo *p)
{
    static const DWORD most = 256 * 1024;
    struct tiff t = {0};
    DWORD size = 0, i, len;
    HANDLE file;
    BYTE *b;

    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) return;
    if ((b = malloc(most)) && ReadFile(file, b, most, &size, NULL) && size > 16)
    {
        if (b[0] == 0xff && b[1] == 0xd8)
        {
            for (i = 2; i + 10 < size && b[i] == 0xff && b[i + 1] != 0xda; i += 2 + len)
            {
                len = b[i + 2] << 8 | b[i + 3];
                if (b[i + 1] != 0xe1 || len < 16 || memcmp(b + i + 4, "Exif\0\0", 6)) continue;
                t.b = b + i + 10;
                t.size = min(size - i - 10, len - 8);
                break;
            }
        }
        else if (!memcmp(b, "II*\0", 4) || !memcmp(b, "MM\0*", 4))
        {
            t.b = b;
            t.size = size;
        }
        if (t.size > 8)
        {
            t.big = t.b[0] == 'M';
            tiff_folder(&t, tiff_u32(&t, 4), 0, p);
        }
    }
    CloseHandle(file);
    free(b);
}

static void read_picture(const WCHAR *path, struct photo *p)
{
    IWICBitmapFrameDecode *frame;
    IWICImagingFactory *factory;
    IWICPixelFormatInfo *info;
    IWICBitmapDecoder *decoder;
    IWICComponentInfo *component;
    WICPixelFormatGUID format;
    UINT t;

    if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&factory))) return;
    if (SUCCEEDED(IWICImagingFactory_CreateDecoderFromFilename(factory, path, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder)))
    {
        if (SUCCEEDED(IWICBitmapDecoder_GetFrame(decoder, 0, &frame)))
        {
            IWICBitmapFrameDecode_GetSize(frame, &p->width, &p->height);
            IWICBitmapFrameDecode_GetResolution(frame, &p->dpi_x, &p->dpi_y);
            if (SUCCEEDED(IWICBitmapFrameDecode_GetPixelFormat(frame, &format))
                    && SUCCEEDED(IWICImagingFactory_CreateComponentInfo(factory, &format, &component)))
            {
                if (SUCCEEDED(IWICComponentInfo_QueryInterface(component, &IID_IWICPixelFormatInfo, (void **)&info)))
                {
                    IWICPixelFormatInfo_GetBitsPerPixel(info, &p->bits);
                    IWICPixelFormatInfo_Release(info);
                }
                IWICComponentInfo_Release(component);
            }
            IWICBitmapFrameDecode_Release(frame);
        }
        IWICBitmapDecoder_Release(decoder);
    }
    IWICImagingFactory_Release(factory);
    if (p->turn > 4 && p->turn < 9)             /* a camera held upright: as the picture is seen */
    {
        t = p->width;
        p->width = p->height;
        p->height = t;
    }
}

/* ---- the properties */

/* what a file is by the end of its name; the registry may say something else */
static PERCEIVED perceived_type(const struct file_store *store)
{
    static const struct { PERCEIVED type; const WCHAR *name, *ends; } types[] =
    {
        {PERCEIVED_TYPE_IMAGE, L"image", L".jpg.jpeg.jpe.jfif.png.gif.bmp.dib.tif.tiff.ico.wdp.jxr.webp.heic.heif.avif.svg.dng.cr2.nef.arw."},
        {PERCEIVED_TYPE_AUDIO, L"audio", L".mp3.wav.wma.m4a.aac.flac.ogg.opus.mid.midi.aif.aiff."},
        {PERCEIVED_TYPE_VIDEO, L"video", L".mp4.m4v.mov.avi.wmv.mkv.webm.mpg.mpeg.m2ts.mts.3gp.flv."},
        {PERCEIVED_TYPE_TEXT, L"text", L".txt.log.ini.csv.c.cpp.h.hpp.cs.py.js.json.xml.html.htm.css.md.inf.reg.bat.cmd.ps1."},
        {PERCEIVED_TYPE_DOCUMENT, L"document", L".doc.docx.xls.xlsx.ppt.pptx.pdf.rtf.odt.ods.odp."},
        {PERCEIVED_TYPE_COMPRESSED, L"compressed", L".zip.7z.rar.gz.tar.cab."},
        {PERCEIVED_TYPE_SYSTEM, L"system", L".dll.sys.ocx.cpl."},
        {PERCEIVED_TYPE_APPLICATION, L"application", L".exe.com.msi."},
    };
    WCHAR said[40], find[24];
    DWORD size = sizeof(said);
    const WCHAR *end;
    unsigned int i;

    if (store->folder || !store->path) return PERCEIVED_TYPE_UNKNOWN;
    end = PathFindExtensionW(store->path);
    if (!*end || wcslen(end) > ARRAY_SIZE(find) - 2) return PERCEIVED_TYPE_UNSPECIFIED;
    if (!RegGetValueW(HKEY_CLASSES_ROOT, end, L"PerceivedType", RRF_RT_REG_SZ, NULL, said, &size))
        for (i = 0; i < ARRAY_SIZE(types); ++i)
            if (!wcsicmp(said, types[i].name)) return types[i].type;
    wcscpy(find, end);
    wcscat(find, L".");
    for (i = 0; i < ARRAY_SIZE(types); ++i)
        if (StrStrIW(types[i].ends, find)) return types[i].type;
    return PERCEIVED_TYPE_UNSPECIFIED;
}

static const PROPERTYKEY *const photo_keys[] =
{
    &PKEY_Image_HorizontalSize, &PKEY_Image_VerticalSize, &PKEY_Image_Dimensions, &PKEY_Image_BitDepth, &PKEY_Image_HorizontalResolution,
    &PKEY_Image_VerticalResolution, &PKEY_Photo_Orientation, &PKEY_Photo_DateTaken, &PKEY_Photo_CameraManufacturer, &PKEY_Photo_CameraModel,
    &PKEY_Photo_FNumber, &PKEY_Photo_ExposureTime, &PKEY_Photo_ISOSpeed, &PKEY_Photo_FocalLength, &PKEY_Title, &PKEY_Subject, &PKEY_Rating,
    &PKEY_MIMEType,
};

static const PROPERTYKEY *const file_keys[] =
{
    &PKEY_Size, &PKEY_DateModified, &PKEY_DateCreated, &PKEY_DateAccessed, &PKEY_FileAttributes, &PKEY_ItemNameDisplay, &PKEY_ItemTypeText,
    &PKEY_ItemType, &PKEY_ParsingName, &PKEY_ParsingPath, &PKEY_SFGAOFlags, &PKEY_PerceivedType, &PKEY_FileName, &PKEY_FileExtension,
    &PKEY_ItemName, &PKEY_ItemPathDisplay, &PKEY_ItemFolderPathDisplay, &PKEY_ItemFolderNameDisplay, &PKEY_Kind, &PKEY_ContentType,
    &PKEY_IsFolder, &PKEY_ComputerName,
};

static HRESULT text(PROPVARIANT *v, const WCHAR *s)
{
    HRESULT hr;

    if (!s || !*s) return S_OK;
    if (SUCCEEDED(hr = SHStrDupW(s, &v->pwszVal))) v->vt = VT_LPWSTR;
    return hr;
}

static HRESULT number(PROPVARIANT *v, UINT n)
{
    v->vt = VT_UI4;
    v->ulVal = n;
    return S_OK;
}

static HRESULT real(PROPVARIANT *v, double n)
{
    if (!n) return S_OK;
    v->vt = VT_R8;
    v->dblVal = n;
    return S_OK;
}

static HRESULT date(PROPVARIANT *v, const FILETIME *t)
{
    v->vt = VT_FILETIME;
    v->filetime = *t;
    return S_OK;
}

static HRESULT photo_property(struct file_store *store, REFPROPERTYKEY key, PROPVARIANT *v)
{
    struct photo *p = &store->photo;
    SYSTEMTIME s = {0}, utc;
    WCHAR buffer[60];
    FILETIME ft;
    int y, mo, d, h, mi, se;

    if (perceived_type(store) != PERCEIVED_TYPE_IMAGE) return S_OK;
    if (!store->have_photo)
    {
        store->have_photo = TRUE;
        read_exif(store->path, p);
        read_picture(store->path, p);
    }
    if (IsEqualPropertyKey(*key, PKEY_Image_HorizontalSize)) return p->width ? number(v, p->width) : S_OK;
    if (IsEqualPropertyKey(*key, PKEY_Image_VerticalSize)) return p->width ? number(v, p->height) : S_OK;
    if (IsEqualPropertyKey(*key, PKEY_Image_Dimensions))
    {
        swprintf(buffer, ARRAY_SIZE(buffer), L"\x202a%u x %u\x202c", p->width, p->height);
        return p->width ? text(v, buffer) : S_OK;
    }
    if (IsEqualPropertyKey(*key, PKEY_Image_BitDepth)) return p->bits ? number(v, p->bits) : S_OK;
    if (IsEqualPropertyKey(*key, PKEY_Image_HorizontalResolution)) return real(v, p->dpi_x);
    if (IsEqualPropertyKey(*key, PKEY_Image_VerticalResolution)) return real(v, p->dpi_y);
    if (IsEqualPropertyKey(*key, PKEY_Photo_Orientation) || IsEqualPropertyKey(*key, PKEY_Photo_ISOSpeed))
    {
        WORD n = IsEqualPropertyKey(*key, PKEY_Photo_Orientation) ? p->turn : p->iso;

        if (!n) return S_OK;
        v->vt = VT_UI2;
        v->uiVal = n;
        return S_OK;
    }
    if (IsEqualPropertyKey(*key, PKEY_Photo_DateTaken))
    {
        /* the time where the photo was made is taken for that of this place */
        if (swscanf(p->day, L"%4d:%2d:%2d %2d:%2d:%2d", &y, &mo, &d, &h, &mi, &se) != 6) return S_OK;
        s.wYear = y;
        s.wMonth = mo;
        s.wDay = d;
        s.wHour = h;
        s.wMinute = mi;
        s.wSecond = se;
        if (!TzSpecificLocalTimeToSystemTime(NULL, &s, &utc) || !SystemTimeToFileTime(&utc, &ft)) return S_OK;
        return date(v, &ft);
    }
    if (IsEqualPropertyKey(*key, PKEY_Photo_CameraManufacturer)) return text(v, p->maker);
    if (IsEqualPropertyKey(*key, PKEY_Photo_CameraModel)) return text(v, p->model);
    if (IsEqualPropertyKey(*key, PKEY_Photo_FNumber)) return real(v, p->fnumber);
    if (IsEqualPropertyKey(*key, PKEY_Photo_ExposureTime)) return real(v, p->seconds);
    if (IsEqualPropertyKey(*key, PKEY_Photo_FocalLength)) return real(v, p->length);
    if (IsEqualPropertyKey(*key, PKEY_Title) || IsEqualPropertyKey(*key, PKEY_Subject)) return text(v, p->title);
    if (IsEqualPropertyKey(*key, PKEY_Rating)) return p->rating ? number(v, p->rating) : S_OK;
    return S_OK;
}

static HRESULT content_type(const struct file_store *store, PROPVARIANT *v)
{
    WCHAR buffer[200];
    DWORD size = sizeof(buffer);

    if (store->folder || !*PathFindExtensionW(store->path)) return S_OK;
    if (RegGetValueW(HKEY_CLASSES_ROOT, PathFindExtensionW(store->path), L"Content Type", RRF_RT_REG_SZ, NULL, buffer, &size)) return S_OK;
    return text(v, buffer);
}

static HRESULT file_property(struct file_store *store, REFPROPERTYKEY key, PROPVARIANT *v)
{
    const WCHAR *path = store->path, *name;
    WCHAR *folder, *s;
    SHFILEINFOW info;
    HRESULT hr;
    SFGAOF flags;
    unsigned int i;

    PropVariantInit(v);
    if (IsEqualPropertyKey(*key, PKEY_ItemNameDisplay) && !path)
    {
        if (FAILED(hr = IShellItem2_GetDisplayName(store->item, SIGDN_NORMALDISPLAY, &s))) return S_OK;
        hr = text(v, s);
        CoTaskMemFree(s);
        return hr;
    }
    if (IsEqualPropertyKey(*key, PKEY_SFGAOFlags))
    {
        if (FAILED(IShellItem2_GetAttributes(store->item, ~(SFGAO_VALIDATE | SFGAO_CONTENTSMASK), &flags))) return S_OK;
        return number(v, flags);
    }
    if (!path) return S_OK;
    name = PathFindFileNameW(path);

    if (IsEqualPropertyKey(*key, PKEY_Size))
    {
        if (store->folder) return S_OK;
        v->vt = VT_UI8;
        v->uhVal.QuadPart = (ULONGLONG)store->data.nFileSizeHigh << 32 | store->data.nFileSizeLow;
        return S_OK;
    }
    if (IsEqualPropertyKey(*key, PKEY_DateModified)) return date(v, &store->data.ftLastWriteTime);
    if (IsEqualPropertyKey(*key, PKEY_DateCreated)) return date(v, &store->data.ftCreationTime);
    if (IsEqualPropertyKey(*key, PKEY_DateAccessed)) return date(v, &store->data.ftLastAccessTime);
    if (IsEqualPropertyKey(*key, PKEY_FileAttributes)) return number(v, store->data.dwFileAttributes);
    if (IsEqualPropertyKey(*key, PKEY_ItemNameDisplay) || IsEqualPropertyKey(*key, PKEY_ParsingName) || IsEqualPropertyKey(*key, PKEY_FileName)
            || IsEqualPropertyKey(*key, PKEY_ItemName)) return text(v, name);
    if (IsEqualPropertyKey(*key, PKEY_ItemTypeText))
    {
        memset(&info, 0, sizeof(info));
        SHGetFileInfoW(path, store->data.dwFileAttributes, &info, sizeof(info), SHGFI_TYPENAME | SHGFI_USEFILEATTRIBUTES);
        return text(v, info.szTypeName);
    }
    if (IsEqualPropertyKey(*key, PKEY_ItemType)) return text(v, store->folder ? L"Directory" : PathFindExtensionW(path));
    if (IsEqualPropertyKey(*key, PKEY_FileExtension)) return store->folder ? S_OK : text(v, PathFindExtensionW(path));
    if (IsEqualPropertyKey(*key, PKEY_ParsingPath) || IsEqualPropertyKey(*key, PKEY_ItemPathDisplay)) return text(v, path);
    if (IsEqualPropertyKey(*key, PKEY_ItemFolderPathDisplay) || IsEqualPropertyKey(*key, PKEY_ItemFolderNameDisplay))
    {
        if (!(folder = wcsdup(path))) return E_OUTOFMEMORY;
        PathRemoveFileSpecW(folder);
        hr = text(v, IsEqualPropertyKey(*key, PKEY_ItemFolderNameDisplay) ? PathFindFileNameW(folder) : folder);
        free(folder);
        return hr;
    }
    if (IsEqualPropertyKey(*key, PKEY_PerceivedType))
    {
        v->vt = VT_I4;
        v->lVal = perceived_type(store);
        return S_OK;
    }
    if (IsEqualPropertyKey(*key, PKEY_IsFolder))
    {
        v->vt = VT_BOOL;
        v->boolVal = store->folder ? VARIANT_TRUE : VARIANT_FALSE;
        return S_OK;
    }
    if (IsEqualPropertyKey(*key, PKEY_ComputerName))
    {
        WCHAR computer[MAX_COMPUTERNAME_LENGTH + 1];
        DWORD size = ARRAY_SIZE(computer);

        return GetComputerNameW(computer, &size) ? text(v, computer) : S_OK;
    }
    if (IsEqualPropertyKey(*key, PKEY_Kind))
    {
        const WCHAR *kind;

        switch (perceived_type(store))
        {
        case PERCEIVED_TYPE_IMAGE: kind = L"picture"; break;
        case PERCEIVED_TYPE_AUDIO: kind = L"music"; break;
        case PERCEIVED_TYPE_VIDEO: kind = L"video"; break;
        case PERCEIVED_TYPE_TEXT: case PERCEIVED_TYPE_DOCUMENT: kind = L"document"; break;
        case PERCEIVED_TYPE_APPLICATION: kind = L"program"; break;
        default: kind = store->folder ? L"folder" : NULL; break;
        }
        return kind ? InitPropVariantFromStringVector(&kind, 1, v) : S_OK;
    }
    if (IsEqualPropertyKey(*key, PKEY_ContentType)) return content_type(store, v);
    if (IsEqualPropertyKey(*key, PKEY_MIMEType)) return perceived_type(store) == PERCEIVED_TYPE_IMAGE ? content_type(store, v) : S_OK;
    for (i = 0; i < ARRAY_SIZE(photo_keys); ++i)
        if (IsEqualPropertyKey(*key, *photo_keys[i])) return photo_property(store, key, v);
    return S_OK;
}

/* ---- IPropertyStore */

static HRESULT WINAPI file_store_QueryInterface(IPropertyStore *iface, REFIID riid, void **out)
{
    struct file_store *store = impl_from_IPropertyStore(iface);

    if (IsEqualIID(riid, &IID_IPropertyStore) || IsEqualIID(riid, &IID_IUnknown)) *out = iface;
    else if (IsEqualIID(riid, &IID_IPropertyStoreCapabilities)) *out = &store->IPropertyStoreCapabilities_iface;
    else
    {
        WARN("no interface %s\n", debugstr_guid(riid));
        *out = NULL;
        return E_NOINTERFACE;
    }
    IPropertyStore_AddRef(iface);
    return S_OK;
}

static ULONG WINAPI file_store_AddRef(IPropertyStore *iface)
{
    return InterlockedIncrement(&impl_from_IPropertyStore(iface)->ref);
}

static ULONG WINAPI file_store_Release(IPropertyStore *iface)
{
    struct file_store *store = impl_from_IPropertyStore(iface);
    ULONG ref = InterlockedDecrement(&store->ref);

    if (!ref)
    {
        IShellItem2_Release(store->item);
        CoTaskMemFree(store->path);
        free(store);
    }
    return ref;
}

/* those that are there: the one with the number INDEX (~0: only how many) */
static HRESULT file_store_nth(struct file_store *store, DWORD index, PROPERTYKEY *key, DWORD *count)
{
    PROPVARIANT v;
    DWORD i, n = 0;

    for (i = 0; i < ARRAY_SIZE(file_keys) + ARRAY_SIZE(photo_keys); ++i)
    {
        const PROPERTYKEY *k = i < ARRAY_SIZE(file_keys) ? file_keys[i] : photo_keys[i - ARRAY_SIZE(file_keys)];

        if (FAILED(file_property(store, k, &v)) || v.vt == VT_EMPTY) continue;
        PropVariantClear(&v);
        if (n++ != index) continue;
        *key = *k;
        return S_OK;
    }
    if (count) *count = n;
    return E_INVALIDARG;
}

static HRESULT WINAPI file_store_GetCount(IPropertyStore *iface, DWORD *count)
{
    PROPERTYKEY key;

    TRACE("%p, %p\n", iface, count);
    if (!count) return E_INVALIDARG;
    file_store_nth(impl_from_IPropertyStore(iface), ~0u, &key, count);
    return S_OK;
}

static HRESULT WINAPI file_store_GetAt(IPropertyStore *iface, DWORD index, PROPERTYKEY *key)
{
    TRACE("%p, %lu, %p\n", iface, index, key);
    if (!key) return E_POINTER;
    return file_store_nth(impl_from_IPropertyStore(iface), index, key, NULL);
}

static HRESULT WINAPI file_store_GetValue(IPropertyStore *iface, REFPROPERTYKEY key, PROPVARIANT *value)
{
    TRACE("%p, {%s, %lu}, %p\n", iface, debugstr_guid(&key->fmtid), key->pid, value);
    if (!key || !value) return E_POINTER;
    return file_property(impl_from_IPropertyStore(iface), key, value);
}

static HRESULT WINAPI file_store_SetValue(IPropertyStore *iface, REFPROPERTYKEY key, REFPROPVARIANT value)
{
    FIXME("properties are not written into files: {%s, %lu}\n", debugstr_guid(&key->fmtid), key->pid);
    return STG_E_ACCESSDENIED;
}

static HRESULT WINAPI file_store_Commit(IPropertyStore *iface)
{
    return S_OK;
}

static const IPropertyStoreVtbl file_store_vtbl =
{
    file_store_QueryInterface,
    file_store_AddRef,
    file_store_Release,
    file_store_GetCount,
    file_store_GetAt,
    file_store_GetValue,
    file_store_SetValue,
    file_store_Commit,
};

static HRESULT WINAPI file_caps_QueryInterface(IPropertyStoreCapabilities *iface, REFIID riid, void **out)
{
    return file_store_QueryInterface(&impl_from_IPropertyStoreCapabilities(iface)->IPropertyStore_iface, riid, out);
}

static ULONG WINAPI file_caps_AddRef(IPropertyStoreCapabilities *iface)
{
    return file_store_AddRef(&impl_from_IPropertyStoreCapabilities(iface)->IPropertyStore_iface);
}

static ULONG WINAPI file_caps_Release(IPropertyStoreCapabilities *iface)
{
    return file_store_Release(&impl_from_IPropertyStoreCapabilities(iface)->IPropertyStore_iface);
}

static HRESULT WINAPI file_caps_IsPropertyWritable(IPropertyStoreCapabilities *iface, REFPROPERTYKEY key)
{
    return S_FALSE;
}

static const IPropertyStoreCapabilitiesVtbl file_caps_vtbl =
{
    file_caps_QueryInterface,
    file_caps_AddRef,
    file_caps_Release,
    file_caps_IsPropertyWritable,
};

HRESULT shell_item_get_store(IShellItem2 *item, REFIID riid, void **out)
{
    struct file_store *store;
    HRESULT hr;

    *out = NULL;
    if (!(store = calloc(1, sizeof(*store)))) return E_OUTOFMEMORY;
    store->IPropertyStore_iface.lpVtbl = &file_store_vtbl;
    store->IPropertyStoreCapabilities_iface.lpVtbl = &file_caps_vtbl;
    store->ref = 1;
    IShellItem2_AddRef(store->item = item);
    if (FAILED(IShellItem2_GetDisplayName(item, SIGDN_FILESYSPATH, &store->path))) store->path = NULL;
    if (store->path && !GetFileAttributesExW(store->path, GetFileExInfoStandard, &store->data))
    {
        hr = HRESULT_FROM_WIN32(GetLastError());
        IPropertyStore_Release(&store->IPropertyStore_iface);
        return hr;
    }
    store->folder = !!(store->data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    hr = IPropertyStore_QueryInterface(&store->IPropertyStore_iface, riid, out);
    IPropertyStore_Release(&store->IPropertyStore_iface);
    return hr;
}

/* S_OK and VT_EMPTY: it has no such property */
HRESULT shell_item_get_property(IShellItem2 *item, REFPROPERTYKEY key, PROPVARIANT *value)
{
    IPropertyStore *store;
    HRESULT hr;

    PropVariantInit(value);
    if (FAILED(hr = shell_item_get_store(item, &IID_IPropertyStore, (void **)&store))) return hr;
    hr = IPropertyStore_GetValue(store, key, value);
    IPropertyStore_Release(store);
    return hr;
}
