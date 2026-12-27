/*
 *
 * Copyright 2008 Alistair Leslie-Hughes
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

#include "ntstatus.h"
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "wine/debug.h"

#include "slpublic.h"
#include "slerror.h"

WINE_DEFAULT_DEBUG_CHANNEL(slc);

#define MYOS_SL_E_PRODUCT_SKU_NOT_INSTALLED    0xC004F015
static HRESULT myos_sku_list(const SLID *app, UINT *count, SLID **ids);
static HRESULT myos_service_info(const WCHAR *name, UINT *type, UINT *size, BYTE **value);
static HRESULT myos_status_list(const SLID *app, const SLID *product, UINT *count, SL_LICENSING_STATUS **status);
static HRESULT myos_sku_info(const SLID *product, const WCHAR *name, UINT *type, UINT *size, BYTE **value);

HRESULT WINAPI SLGetLicensingStatusInformation(HSLC handle, const SLID *app, const SLID *product,
                                               LPCWSTR name, UINT *count, SL_LICENSING_STATUS **status)
{
    FIXME("(%p %s %s %s %p %p) the installed products, none of them licensed\n", handle,
          wine_dbgstr_guid(app), wine_dbgstr_guid(product), debugstr_w(name), count, status );

    if (!count || !status) return E_INVALIDARG;
    return myos_status_list(app, product, count, status);
}

HRESULT WINAPI SLOpen(HSLC *handle)
{
    FIXME("(%p) stub\n", handle );

    if (!handle)
        return E_INVALIDARG;

    *handle = (HSLC)0xdeadbeef;

    return S_OK;
}

HRESULT WINAPI SLClose(HSLC handle)
{
    FIXME("(%p) stub\n", handle );

    return S_OK;
}

HRESULT WINAPI SLPersistApplicationPolicies(const SLID *app, const SLID *product, DWORD flags)
{
    FIXME("(%s,%s,%lx) stub\n", wine_dbgstr_guid(app), wine_dbgstr_guid(product), flags);

    if (!app)
        return E_INVALIDARG;

    return S_OK;
}

/* ---- MyOS: a licence store -------------------------------------------------------------------
 * Installers hand licence files and product keys to the Software Protection Platform and stop when
 * that fails (Microsoft 365's integrator.exe: "Licenses Installation", 0x80000100, after the
 * unimplemented SLInstallLicense).  This keeps what was handed over - licence files as files, product
 * keys as an id with the key's algorithm and its last five characters (never the key itself) - under
 * <system directory>\spp\store\myos, hands the ids back and lists them.  It grants nothing: no right
 * is consumed, no licence is evaluated, nothing is activated. */

#define MYOS_SL_ID_LICENSE_FILE       2
#define MYOS_SL_ID_PKEY               4
#define MYOS_SL_ID_ALL_LICENSE_FILES  6
#define MYOS_SL_E_LICENSE_FILE_NOT_INSTALLED  0xC004F011
#define MYOS_SL_E_PKEY_NOT_INSTALLED          0xC004F014

static void myos_store_dir(WCHAR *path, const WCHAR *sub)
{
    static const WCHAR parts[3][8] = { L"\\spp", L"\\store", L"\\myos" };
    int i;
    GetSystemDirectoryW(path, MAX_PATH);
    for (i = 0; i < 3; i++)
    {
        lstrcatW(path, parts[i]);
        CreateDirectoryW(path, NULL);
    }
    lstrcatW(path, sub);
    CreateDirectoryW(path, NULL);
}

/* a stable id for a piece of data: the same licence file or key gets the same id every time */
static void myos_id_of(const BYTE *data, UINT len, UINT seed, GUID *id)
{
    ULONGLONG a = 0xcbf29ce484222325ull ^ seed, b = 0x84222325cbf29ce4ull + seed;
    UINT i;
    for (i = 0; i < len; i++)
    {
        a = (a ^ data[i]) * 0x100000001b3ull;
        b = (b + data[i]) * 0x9e3779b97f4a7c15ull;
        b ^= b >> 29;
    }
    memcpy(id, &a, 8);
    memcpy((BYTE *)id + 8, &b, 8);
}

static void myos_id_name(const GUID *id, const WCHAR *ext, WCHAR *name)
{
    static const WCHAR hex[] = L"0123456789abcdef";
    const BYTE *p = (const BYTE *)id;
    int i, n = 0;
    name[n++] = '\\';
    for (i = 0; i < 16; i++)
    {
        name[n++] = hex[p[i] >> 4];
        name[n++] = hex[p[i] & 15];
    }
    name[n] = 0;
    lstrcatW(name, ext);
}

static BOOL myos_name_id(const WCHAR *name, GUID *id)
{
    BYTE *p = (BYTE *)id;
    int i;
    for (i = 0; i < 32; i++)
    {
        WCHAR c = name[i];
        int v = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
        if (v < 0) return FALSE;
        if (i & 1) p[i / 2] |= v; else p[i / 2] = v << 4;
    }
    return name[32] == '.';
}

static HRESULT myos_store_write(const WCHAR *sub, const WCHAR *ext, const GUID *id, const void *data, UINT len)
{
    WCHAR path[MAX_PATH + 80], name[48];
    HANDLE file;
    DWORD written = 0;
    BOOL ok;

    myos_store_dir(path, sub);
    myos_id_name(id, ext, name);
    lstrcatW(path, name);
    file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());
    ok = WriteFile(file, data, len, &written, NULL) && written == len;
    CloseHandle(file);
    if (!ok)
    {
        DeleteFileW(path);
        return HRESULT_FROM_WIN32(ERROR_WRITE_FAULT);
    }
    return S_OK;
}

static BOOL myos_store_delete(const WCHAR *sub, const WCHAR *ext, const GUID *id)
{
    WCHAR path[MAX_PATH + 80], name[48];
    myos_store_dir(path, sub);
    myos_id_name(id, ext, name);
    lstrcatW(path, name);
    return DeleteFileW(path);
}

static HRESULT myos_store_list(const WCHAR *sub, UINT *count, SLID **ids)
{
    WCHAR path[MAX_PATH + 80];
    WIN32_FIND_DATAW fd;
    HANDLE find;
    UINT n = 0, cap = 16;
    SLID *list = LocalAlloc(LMEM_ZEROINIT, cap * sizeof(*list));

    if (!list) return E_OUTOFMEMORY;
    myos_store_dir(path, sub);
    lstrcatW(path, L"\\*");
    find = FindFirstFileW(path, &fd);
    if (find != INVALID_HANDLE_VALUE)
    {
        do
        {
            GUID id;
            if (!myos_name_id(fd.cFileName, &id)) continue;
            if (n == cap)
            {
                SLID *bigger = LocalAlloc(LMEM_ZEROINIT, cap * 2 * sizeof(*list));
                if (!bigger) break;
                memcpy(bigger, list, n * sizeof(*list));
                LocalFree(list);
                list = bigger;
                cap *= 2;
            }
            list[n++] = id;
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    *count = n;
    *ids = list;
    return S_OK;
}

HRESULT WINAPI SLInstallLicense(HSLC handle, UINT size, const BYTE *blob, SLID *file_id)
{
    GUID id;
    HRESULT hr;

    FIXME("(%p %u %p %p) kept in the MyOS licence store, not evaluated\n", handle, size, blob, file_id);
    if (!blob || !size || !file_id) return E_INVALIDARG;
    myos_id_of(blob, size, 1, &id);
    hr = myos_store_write(L"\\licenses", L".xrm-ms", &id, blob, size);
    if (SUCCEEDED(hr)) *file_id = id;
    return hr;
}

HRESULT WINAPI SLUninstallLicense(HSLC handle, const SLID *file_id)
{
    FIXME("(%p %s)\n", handle, wine_dbgstr_guid(file_id));
    if (!file_id) return E_INVALIDARG;
    return myos_store_delete(L"\\licenses", L".xrm-ms", file_id) ? S_OK : MYOS_SL_E_LICENSE_FILE_NOT_INSTALLED;
}

HRESULT WINAPI SLInstallProofOfPurchase(HSLC handle, const WCHAR *algorithm, const WCHAR *key, UINT size,
                                        BYTE *data, SLID *pkey_id)
{
    WCHAR text[160];
    GUID id;
    HRESULT hr;
    int len;

    FIXME("(%p %s <key> %u %p %p) noted in the MyOS licence store, not validated\n", handle,
          debugstr_w(algorithm), size, data, pkey_id);
    if (!key || !key[0] || !pkey_id) return E_INVALIDARG;
    len = lstrlenW(key);
    myos_id_of((const BYTE *)key, len * sizeof(WCHAR), 2, &id);
    /* what is kept: the algorithm and the last five characters, as Windows shows them */
    lstrcpynW(text, algorithm ? algorithm : L"", 100);
    lstrcatW(text, L"\r\n");
    lstrcatW(text, len > 5 ? key + len - 5 : key);
    lstrcatW(text, L"\r\n");
    hr = myos_store_write(L"\\pkeys", L".txt", &id, text, lstrlenW(text) * sizeof(WCHAR));
    if (SUCCEEDED(hr)) *pkey_id = id;
    return hr;
}

HRESULT WINAPI SLUninstallProofOfPurchase(HSLC handle, const SLID *pkey_id)
{
    FIXME("(%p %s)\n", handle, wine_dbgstr_guid(pkey_id));
    if (!pkey_id) return E_INVALIDARG;
    return myos_store_delete(L"\\pkeys", L".txt", pkey_id) ? S_OK : MYOS_SL_E_PKEY_NOT_INSTALLED;
}

HRESULT WINAPI SLGetInstalledProductKeyIds(HSLC handle, const SLID *product, UINT *count, SLID **ids)
{
    FIXME("(%p %s %p %p) every key of the MyOS licence store\n", handle, wine_dbgstr_guid(product), count, ids);
    if (!count || !ids) return E_INVALIDARG;
    return myos_store_list(L"\\pkeys", count, ids);
}

HRESULT WINAPI SLGetSLIDList(HSLC handle, UINT query_type, const SLID *query_id, UINT return_type,
                             UINT *count, SLID **ids)
{
    FIXME("(%p %u %s %u %p %p) semi-stub\n", handle, query_type, wine_dbgstr_guid(query_id), return_type, count, ids);
    if (!count || !ids) return E_INVALIDARG;
    if (return_type == MYOS_SL_ID_LICENSE_FILE || return_type == MYOS_SL_ID_ALL_LICENSE_FILES)
        return myos_store_list(L"\\licenses", count, ids);
    if (return_type == MYOS_SL_ID_PKEY)
        return myos_store_list(L"\\pkeys", count, ids);
    if (return_type == 1 /* SL_ID_PRODUCT_SKU */)
        return myos_sku_list(query_type == 0 /* SL_ID_APPLICATION */ ? query_id : NULL, count, ids);
    /* applications and single licences are not listed */
    *count = 0;
    *ids = LocalAlloc(LMEM_ZEROINIT, sizeof(SLID));
    return *ids ? S_OK : E_OUTOFMEMORY;
}

HRESULT WINAPI SLGetLicenseInformation(HSLC handle, const SLID *license, const WCHAR *name, UINT *type,
                                       UINT *size, BYTE **value)
{
    FIXME("(%p %s %s %p %p %p) stub\n", handle, wine_dbgstr_guid(license), debugstr_w(name), type, size, value);
    return SL_E_VALUE_NOT_FOUND;
}

HRESULT WINAPI SLGetPKeyInformation(HSLC handle, const SLID *pkey, const WCHAR *name, UINT *type,
                                    UINT *size, BYTE **value)
{
    FIXME("(%p %s %s %p %p %p) stub\n", handle, wine_dbgstr_guid(pkey), debugstr_w(name), type, size, value);
    return SL_E_VALUE_NOT_FOUND;
}

HRESULT WINAPI SLGetPolicyInformationDWORD(HSLC handle, const WCHAR *name, DWORD *value)
{
    FIXME("(%p %s %p) stub\n", handle, debugstr_w(name), value);
    return SL_E_VALUE_NOT_FOUND;
}

HRESULT WINAPI SLConsumeRight(HSLC handle, const SLID *app, const SLID *product, const WCHAR *right, void *reserved)
{
    FIXME("(%p %s %s %s %p) no right is granted\n", handle, wine_dbgstr_guid(app), wine_dbgstr_guid(product),
          debugstr_w(right), reserved);
    return SL_E_RIGHT_NOT_GRANTED;
}

/* ---- MyOS: the queries a program makes at run time ---------------------------------------------
 * Nothing is licensed by this store, and every query says so in the way the Software Protection
 * Platform does: policies load (an empty set), a single policy / property is "value not found",
 * events register and never fire.  Microsoft Office asks these at every start; as unimplemented
 * exports they ended the program. */

HRESULT WINAPI SLLoadApplicationPolicies(const SLID *app, const SLID *product, DWORD flags, void **context)
{
    FIXME("(%s %s %#lx %p) an empty policy set\n", wine_dbgstr_guid(app), wine_dbgstr_guid(product), flags, context);
    if (!context) return E_INVALIDARG;
    *context = (void *)(ULONG_PTR)0x534c5031;      /* "SLP1": nothing behind it */
    return S_OK;
}

HRESULT WINAPI SLUnloadApplicationPolicies(void *context, DWORD flags)
{
    TRACE("(%p %#lx)\n", context, flags);
    return S_OK;
}

HRESULT WINAPI SLGetApplicationPolicy(void *context, const WCHAR *name, UINT *type, UINT *size, BYTE **value)
{
    FIXME("(%p %s %p %p %p) not found\n", context, debugstr_w(name), type, size, value);
    return SL_E_VALUE_NOT_FOUND;
}

HRESULT WINAPI SLGetPolicyInformation(HSLC handle, const WCHAR *name, UINT *type, UINT *size, BYTE **value)
{
    FIXME("(%p %s %p %p %p) not found\n", handle, debugstr_w(name), type, size, value);
    return SL_E_VALUE_NOT_FOUND;
}

HRESULT WINAPI SLGetProductSkuInformation(HSLC handle, const SLID *product, const WCHAR *name, UINT *type,
                                          UINT *size, BYTE **value)
{
    HRESULT hr = myos_sku_info(product, name, type, size, value);
    FIXME("(%p %s %s %p %p %p) from the licence files: %#lx\n", handle, wine_dbgstr_guid(product),
          debugstr_w(name), type, size, value, hr);
    return hr;
}

HRESULT WINAPI SLGetApplicationInformation(HSLC handle, const SLID *app, const WCHAR *name, UINT *type,
                                           UINT *size, BYTE **value)
{
    FIXME("(%p %s %s %p %p %p) not found\n", handle, wine_dbgstr_guid(app), debugstr_w(name), type, size, value);
    return SL_E_VALUE_NOT_FOUND;
}

HRESULT WINAPI SLGetServiceInformation(HSLC handle, const WCHAR *name, UINT *type, UINT *size, BYTE **value)
{
    HRESULT hr = myos_service_info(name, type, size, value);
    FIXME("(%p %s %p %p %p) %#lx\n", handle, debugstr_w(name), type, size, value, hr);
    return hr;
}

HRESULT WINAPI SLGetGenuineInformation(const SLID *app, const WCHAR *name, UINT *type, UINT *size, BYTE **value)
{
    FIXME("(%s %s %p %p %p) not found\n", wine_dbgstr_guid(app), debugstr_w(name), type, size, value);
    return SL_E_VALUE_NOT_FOUND;
}

HRESULT WINAPI SLRegisterEvent(HSLC handle, const WCHAR *name, const SLID *app, HANDLE event)
{
    FIXME("(%p %s %s %p) noted, never signalled\n", handle, debugstr_w(name), wine_dbgstr_guid(app), event);
    return S_OK;
}

HRESULT WINAPI SLUnregisterEvent(HSLC handle, const WCHAR *name, const SLID *app, HANDLE event)
{
    TRACE("(%p %s %s %p)\n", handle, debugstr_w(name), wine_dbgstr_guid(app), event);
    return S_OK;
}

HRESULT WINAPI SLFireEvent(HSLC handle, const WCHAR *name, const SLID *app)
{
    TRACE("(%p %s %s)\n", handle, debugstr_w(name), wine_dbgstr_guid(app));
    return S_OK;
}

HRESULT WINAPI SLGetLicenseFileId(HSLC handle, UINT size, const BYTE *blob, SLID *file_id)
{
    WCHAR path[MAX_PATH + 80], name[48];
    GUID id;

    TRACE("(%p %u %p %p)\n", handle, size, blob, file_id);
    if (!blob || !size || !file_id) return E_INVALIDARG;
    myos_id_of(blob, size, 1, &id);
    myos_store_dir(path, L"\\licenses");
    myos_id_name(&id, L".xrm-ms", name);
    lstrcatW(path, name);
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return MYOS_SL_E_LICENSE_FILE_NOT_INSTALLED;
    *file_id = id;
    return S_OK;
}

HRESULT WINAPI SLGetLicense(HSLC handle, const SLID *file_id, UINT *size, BYTE **blob)
{
    WCHAR path[MAX_PATH + 80], name[48];
    HANDLE file;
    DWORD len, got = 0;
    BYTE *data;

    TRACE("(%p %s %p %p)\n", handle, wine_dbgstr_guid(file_id), size, blob);
    if (!file_id || !size || !blob) return E_INVALIDARG;
    myos_store_dir(path, L"\\licenses");
    myos_id_name(file_id, L".xrm-ms", name);
    lstrcatW(path, name);
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) return MYOS_SL_E_LICENSE_FILE_NOT_INSTALLED;
    len = GetFileSize(file, NULL);
    data = LocalAlloc(LMEM_ZEROINIT, len ? len : 1);
    if (!data || !ReadFile(file, data, len, &got, NULL) || got != len)
    {
        CloseHandle(file);
        if (data) LocalFree(data);
        return E_FAIL;
    }
    CloseHandle(file);
    *size = len;
    *blob = data;
    return S_OK;
}

HRESULT WINAPI SLGetPKeyId(HSLC handle, const WCHAR *algorithm, const WCHAR *key, UINT size, const BYTE *data, SLID *pkey_id)
{
    WCHAR path[MAX_PATH + 80], name[48];
    GUID id;

    TRACE("(%p %s <key> %u %p %p)\n", handle, debugstr_w(algorithm), size, data, pkey_id);
    if (!key || !key[0] || !pkey_id) return E_INVALIDARG;
    myos_id_of((const BYTE *)key, lstrlenW(key) * sizeof(WCHAR), 2, &id);
    myos_store_dir(path, L"\\pkeys");
    myos_id_name(&id, L".txt", name);
    lstrcatW(path, name);
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return MYOS_SL_E_PKEY_NOT_INSTALLED;
    *pkey_id = id;
    return S_OK;
}

HRESULT WINAPI SLSetCurrentProductKey(HSLC handle, const SLID *product, const SLID *pkey)
{
    FIXME("(%p %s %s) stub\n", handle, wine_dbgstr_guid(product), wine_dbgstr_guid(pkey));
    return S_OK;
}

/* ---- MyOS: the authentication exchange --------------------------------------------------------
 * A program hands the platform a challenge and asks for the platform's signed answer, to tell
 * the real licensing service from an imitation.  There is no such service here and no key to
 * sign with: the challenge is accepted and the answer is refused - never made up. */

#define MYOS_SL_E_NOT_SUPPORTED  0xC004F016

HRESULT WINAPI SLSetAuthenticationData(HSLC handle, UINT size, const BYTE *data)
{
    FIXME("(%p %u %p) accepted, no answer will follow\n", handle, size, data);
    return S_OK;
}

HRESULT WINAPI SLGetAuthenticationResult(HSLC handle, UINT *size, BYTE **data)
{
    FIXME("(%p %p %p) not supported\n", handle, size, data);
    if (size) *size = 0;
    if (data) *data = NULL;
    return MYOS_SL_E_NOT_SUPPORTED;
}

HRESULT WINAPI SLGetActiveLicenseInfo(HSLC handle, const SLID *product, UINT *size, BYTE **data)
{
    FIXME("(%p %s %p %p) no active licence\n", handle, wine_dbgstr_guid(product), size, data);
    if (size) *size = 0;
    if (data) *data = NULL;
    return SL_E_VALUE_NOT_FOUND;
}

#include "winnls.h"
/* ---- MyOS: what the installed licence files say about themselves --------------------------------
 * A licence file names, in clear text, the product (SKU) and the application it belongs to and
 * describes the product.  The platform's "which products are installed, and what is their state"
 * is answered from that: every product with an installed licence file is listed, and its state is
 * the true one here - unlicensed, because no product key is installed and nothing was activated.
 * No licence is evaluated and no right is granted. */

struct myos_lic
{
    char *text;
    UINT  len;
    GUID  sku;
    GUID  app;
    BOOL  has_sku, has_app;
};

static CRITICAL_SECTION myos_lic_cs;
static CRITICAL_SECTION_DEBUG myos_lic_cs_debug =
{
    0, 0, &myos_lic_cs,
    { &myos_lic_cs_debug.ProcessLocksList, &myos_lic_cs_debug.ProcessLocksList },
    0, 0, { (DWORD_PTR)(__FILE__ ": myos_lic_cs") }
};
static CRITICAL_SECTION myos_lic_cs = { &myos_lic_cs_debug, -1, 0, 0, 0, 0 };
static struct myos_lic *myos_lics;
static UINT myos_lic_count;
static UINT myos_lic_files = ~0u;

static int myos_hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* "{D7279DD0-E175-49FE-A623-8FC2FC00AFC4}" */
static BOOL myos_parse_guid(const char *s, UINT len, GUID *id)
{
    BYTE b[16];
    UINT i, n = 0;
    int hi = -1;
    for (i = 0; i < len && n < 16; i++)
    {
        int v = myos_hexval(s[i]);
        if (v < 0) continue;
        if (hi < 0) hi = v;
        else { b[n++] = (BYTE)(hi << 4 | v); hi = -1; }
    }
    if (n != 16) return FALSE;
    id->Data1 = (ULONG)b[0] << 24 | (ULONG)b[1] << 16 | (ULONG)b[2] << 8 | b[3];
    id->Data2 = (USHORT)(b[4] << 8 | b[5]);
    id->Data3 = (USHORT)(b[6] << 8 | b[7]);
    memcpy(id->Data4, b + 8, 8);
    return TRUE;
}

/* the value of <tm:infoStr name="NAME">value</tm:infoStr>; NULL when the file has none */
static const char *myos_info_str(const struct myos_lic *lic, const char *name, UINT *len)
{
    static const char tag[] = "<tm:infoStr name=\"";
    UINT nlen = (UINT)strlen(name), tlen = sizeof(tag) - 1, i, j;

    if (lic->len < tlen + nlen + 2) return NULL;
    for (i = 0; i + tlen + nlen + 2 <= lic->len; i++)
    {
        if (lic->text[i] != '<' || memcmp(lic->text + i, tag, tlen)) continue;
        if (memcmp(lic->text + i + tlen, name, nlen)) continue;
        if (lic->text[i + tlen + nlen] != '"' || lic->text[i + tlen + nlen + 1] != '>') continue;
        j = i + tlen + nlen + 2;
        for (i = j; i < lic->len && lic->text[i] != '<'; i++) ;
        *len = i - j;
        return lic->text + j;
    }
    return NULL;
}

static UINT myos_count_files(const WCHAR *pattern)
{
    WIN32_FIND_DATAW fd;
    HANDLE find = FindFirstFileW(pattern, &fd);
    UINT n = 0;
    if (find == INVALID_HANDLE_VALUE) return 0;
    do { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) n++; } while (FindNextFileW(find, &fd));
    FindClose(find);
    return n;
}

/* (re)read the store when its number of files changed; call with the lock held */
static void myos_lics_load(void)
{
    WCHAR dir[MAX_PATH + 80], path[MAX_PATH + 400];
    WIN32_FIND_DATAW fd;
    HANDLE find;
    UINT files, i;

    myos_store_dir(dir, L"\\licenses");
    lstrcpyW(path, dir);
    lstrcatW(path, L"\\*.xrm-ms");
    files = myos_count_files(path);
    if (files == myos_lic_files) return;

    for (i = 0; i < myos_lic_count; i++) LocalFree(myos_lics[i].text);
    if (myos_lics) LocalFree(myos_lics);
    myos_lics = NULL;
    myos_lic_count = 0;
    myos_lic_files = files;
    if (!files) return;
    if (!(myos_lics = LocalAlloc(LMEM_ZEROINIT, files * sizeof(*myos_lics)))) return;

    find = FindFirstFileW(path, &fd);
    if (find == INVALID_HANDLE_VALUE) return;
    do
    {
        struct myos_lic *lic = &myos_lics[myos_lic_count];
        const char *v;
        HANDLE file;
        DWORD len, got = 0;
        UINT vlen;

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (myos_lic_count >= files) break;
        lstrcpyW(path, dir);
        lstrcatW(path, L"\\");
        lstrcatW(path, fd.cFileName);
        file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        if (file == INVALID_HANDLE_VALUE) continue;
        len = GetFileSize(file, NULL);
        if (len && len < 0x1000000 && (lic->text = LocalAlloc(0, len)) &&
            ReadFile(file, lic->text, len, &got, NULL) && got == len)
        {
            lic->len = len;
            if ((v = myos_info_str(lic, "productSkuId", &vlen))) lic->has_sku = myos_parse_guid(v, vlen, &lic->sku);
            if ((v = myos_info_str(lic, "applicationId", &vlen))) lic->has_app = myos_parse_guid(v, vlen, &lic->app);
            myos_lic_count++;
        }
        else if (lic->text) { LocalFree(lic->text); lic->text = NULL; }
        CloseHandle(file);
    } while (FindNextFileW(find, &fd));
    FindClose(find);
}

/* the distinct products of an application (NULL: of every application); caller frees with LocalFree */
static HRESULT myos_sku_list(const SLID *app, UINT *count, SLID **ids)
{
    SLID *list;
    UINT i, j, n = 0;

    EnterCriticalSection(&myos_lic_cs);
    myos_lics_load();
    if (!(list = LocalAlloc(LMEM_ZEROINIT, (myos_lic_count + 1) * sizeof(SLID))))
    {
        LeaveCriticalSection(&myos_lic_cs);
        return E_OUTOFMEMORY;
    }
    for (i = 0; i < myos_lic_count; i++)
    {
        const struct myos_lic *lic = &myos_lics[i];
        if (!lic->has_sku) continue;
        if (app && (!lic->has_app || memcmp(&lic->app, app, sizeof(GUID)))) continue;
        for (j = 0; j < n; j++) if (!memcmp(&list[j], &lic->sku, sizeof(GUID))) break;
        if (j == n) list[n++] = lic->sku;
    }
    LeaveCriticalSection(&myos_lic_cs);
    *count = n;
    *ids = list;
    return S_OK;
}

static HRESULT myos_status_list(const SLID *app, const SLID *product, UINT *count, SL_LICENSING_STATUS **status)
{
    SL_LICENSING_STATUS *list;
    SLID *ids;
    UINT i, n, out = 0;
    HRESULT hr;

    if (FAILED(hr = myos_sku_list(app, &n, &ids))) return hr;
    if (!(list = LocalAlloc(LMEM_ZEROINIT, (n + 1) * sizeof(*list))))
    {
        LocalFree(ids);
        return E_OUTOFMEMORY;
    }
    for (i = 0; i < n; i++)
    {
        if (product && memcmp(product, &ids[i], sizeof(GUID))) continue;
        list[out].SkuId = ids[i];
        list[out].eStatus = SL_LICENSING_STATUS_UNLICENSED;
        list[out].hrReason = MYOS_SL_E_PKEY_NOT_INSTALLED;      /* no product key belongs to it */
        out++;
    }
    LocalFree(ids);
    if (product && !out)
    {
        LocalFree(list);
        return MYOS_SL_E_PRODUCT_SKU_NOT_INSTALLED;
    }
    *count = out;
    *status = list;
    return S_OK;
}

/* a product's description of itself, from the first of its licence files that has the entry */
static HRESULT myos_sku_info(const SLID *product, const WCHAR *name, UINT *type, UINT *size, BYTE **value)
{
    char key[64];
    const char *v = NULL;
    UINT i, vlen = 0, chars;
    BOOL known = FALSE;
    WCHAR *out;

    if (!product || !name || !size || !value) return E_INVALIDARG;
    if (!lstrcmpiW(name, L"Name")) strcpy(key, "productName");
    else if (!lstrcmpiW(name, L"Description")) strcpy(key, "productDescription");
    else if (!lstrcmpiW(name, L"Author")) strcpy(key, "productAuthor");
    else
    {
        for (i = 0; name[i] && i < sizeof(key) - 1; i++)
        {
            if (name[i] > 0x7e || name[i] == '"' || name[i] == '<') return SL_E_VALUE_NOT_FOUND;
            key[i] = (char)name[i];
        }
        key[i] = 0;
        if (name[i]) return SL_E_VALUE_NOT_FOUND;
    }

    EnterCriticalSection(&myos_lic_cs);
    myos_lics_load();
    for (i = 0; i < myos_lic_count && !v; i++)
    {
        const struct myos_lic *lic = &myos_lics[i];
        if (!lic->has_sku || memcmp(&lic->sku, product, sizeof(GUID))) continue;
        known = TRUE;
        v = myos_info_str(lic, key, &vlen);
    }
    if (!v)
    {
        LeaveCriticalSection(&myos_lic_cs);
        return known ? SL_E_VALUE_NOT_FOUND : MYOS_SL_E_PRODUCT_SKU_NOT_INSTALLED;
    }
    chars = MultiByteToWideChar(CP_UTF8, 0, v, vlen, NULL, 0);
    if (!(out = LocalAlloc(LMEM_ZEROINIT, (chars + 1) * sizeof(WCHAR))))
    {
        LeaveCriticalSection(&myos_lic_cs);
        return E_OUTOFMEMORY;
    }
    MultiByteToWideChar(CP_UTF8, 0, v, vlen, out, chars);
    LeaveCriticalSection(&myos_lic_cs);
    if (type) *type = SL_DATA_SZ;
    *size = (chars + 1) * sizeof(WCHAR);
    *value = (BYTE *)out;
    return S_OK;
}

/* the service's own properties.  "ActivePlugins" is, on Windows, the list of the licensing
 * service's plug-in modules; a program takes its absence for a damaged installation.  Here the
 * one module that does the work is this library. */
static HRESULT myos_service_info(const WCHAR *name, UINT *type, UINT *size, BYTE **value)
{
    WCHAR path[MAX_PATH + 16], *out;
    UINT len;

    if (!name || !size || !value) return E_INVALIDARG;
    if (lstrcmpiW(name, L"ActivePlugins")) return SL_E_VALUE_NOT_FOUND;
    GetSystemDirectoryW(path, MAX_PATH);
    lstrcatW(path, L"\\sppc.dll");
    len = lstrlenW(path);
    if (!(out = LocalAlloc(LMEM_ZEROINIT, (len + 2) * sizeof(WCHAR)))) return E_OUTOFMEMORY;
    memcpy(out, path, len * sizeof(WCHAR));          /* a list of strings: text, 0, 0 */
    if (type) *type = SL_DATA_MULTI_SZ;
    *size = (len + 2) * sizeof(WCHAR);
    *value = (BYTE *)out;
    return S_OK;
}
