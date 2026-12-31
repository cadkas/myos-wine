/*
 * Copyright 2025 Zhiyi Zhang for CodeWeavers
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
#define COBJMACROS
#include <stdlib.h>
#include <wchar.h>

#include "windef.h"
#include "winbase.h"
#include "winnls.h"
#include "winstring.h"
#include "initguid.h"
#include "roapi.h"
#include "appmodel.h"
#define WIDL_using_Windows_Foundation
#define WIDL_using_Windows_Foundation_Collections
#include "windows.foundation.h"
#define WIDL_using_Windows_Globalization
#include "windows.globalization.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(bcp47langs);

HRESULT WINAPI GetFontFallbackLanguageList(const WCHAR *lang, size_t buffer_length, WCHAR *buffer,
                                           size_t *required_buffer_length)
{
    WCHAR locale[LOCALE_NAME_MAX_LENGTH];
    size_t lang_length;

    FIXME("lang %s, buffer_length %Iu, buffer %p, required_buffer_length %p stub!\n",
          wine_dbgstr_w(lang), buffer_length, buffer, required_buffer_length);

    if (!buffer_length || !buffer)
        return E_INVALIDARG;

    if (!lang)
    {
        if (!GetUserDefaultLocaleName(locale, LOCALE_NAME_MAX_LENGTH))
            return E_FAIL;

        lang = locale;
    }

    /* Return the original language as the fallback language list */
    lang_length = wcslen(lang) + 1;
    *required_buffer_length = lang_length;
    if (buffer_length < lang_length)
        return E_NOT_SUFFICIENT_BUFFER;

    memcpy(buffer, lang, lang_length * sizeof(WCHAR));
    return S_OK;
}

/* MyOS (0231): the languages the user has chosen, "de-DE;en-US" */
HRESULT WINAPI GetUserLanguages(WCHAR delim, HSTRING *langs)
{
    ULONG count = 0, len = 0, i, n;
    WCHAR *list;
    HRESULT hr;

    TRACE("%lc, %p\n", delim, langs);

    if (!langs) return E_POINTER;
    *langs = NULL;
    if (!GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, NULL, &len) || len < 3) return E_FAIL;
    if (!(list = malloc(len * sizeof(WCHAR)))) return E_OUTOFMEMORY;
    if (!GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, list, &len)) { free(list); return E_FAIL; }
    n = len - 2;                                /* without the two zeros at its end */
    for (i = 0; i < n; i++) if (!list[i]) list[i] = delim;
    hr = WindowsCreateString(list, n, langs);
    free(list);
    return hr;
}

/* MyOS (0336): those of the user's languages the program's package has texts in, or what it has if there is none */
static HRESULT get_package_languages(WCHAR delim, HSTRING *langs)
{
    static const WCHAR class_name[] = L"Windows.Globalization.ApplicationLanguages";
    IApplicationLanguagesStatics *statics;
    IVectorView_HSTRING *list = NULL;
    UINT32 count = 0, i, len, size = 0;
    WCHAR *text = NULL, *p;
    HSTRING_HEADER header;
    const WCHAR *lang;
    HSTRING str;
    HRESULT hr;

    if (FAILED(hr = WindowsCreateStringReference(class_name, ARRAY_SIZE(class_name) - 1, &header, &str))) return hr;
    if (FAILED(hr = RoGetActivationFactory(str, &IID_IApplicationLanguagesStatics, (void **)&statics))) return hr;
    hr = IApplicationLanguagesStatics_get_Languages(statics, &list);
    if (SUCCEEDED(hr) && list) hr = IVectorView_HSTRING_get_Size(list, &count);
    for (i = 0; SUCCEEDED(hr) && i < count; i++)
    {
        if (FAILED(IVectorView_HSTRING_GetAt(list, i, &str))) continue;
        lang = WindowsGetStringRawBuffer(str, &len);
        if (len && (p = realloc(text, (size + len + 1) * sizeof(WCHAR))))
        {
            text = p;
            if (size) text[size++] = delim;
            memcpy(text + size, lang, len * sizeof(WCHAR));
            size += len;
        }
        WindowsDeleteString(str);
    }
    if (SUCCEEDED(hr)) hr = size ? WindowsCreateString(text, size, langs) : E_FAIL;
    free(text);
    if (list) IVectorView_HSTRING_Release(list);
    IApplicationLanguagesStatics_Release(statics);
    return hr;
}

/* MyOS (0231): of a program that comes from a package; others have none */
HRESULT WINAPI GetApplicationLanguages(HSTRING app, WCHAR delim, HSTRING *langs)
{
    UINT32 len = 0;

    TRACE("%s, %lc, %p\n", debugstr_hstring(app), delim, langs);

    if (!langs) return E_POINTER;
    *langs = NULL;
    if (GetCurrentPackageFullName(&len, NULL) != ERROR_INSUFFICIENT_BUFFER) return HRESULT_FROM_WIN32(APPMODEL_ERROR_NO_PACKAGE);
    if (SUCCEEDED(get_package_languages(delim, langs))) return S_OK;
    return GetUserLanguages(delim, langs);
}

/* MyOS (0231): "zh-Hans-CN;fr" as SetProcessPreferredUILanguages() takes it: "zh-CN", 0, "fr-FR", 0 (and the zero behind every string);
 * names the system does not know are left out, and none comes twice */
HRESULT WINAPI LanguageListAsMuiForm(WCHAR delim, HSTRING langs, BOOL joined, HSTRING *mui)
{
    WCHAR tag[LOCALE_NAME_MAX_LENGTH], name[LOCALE_NAME_MAX_LENGTH], *list, *p;
    const WCHAR *s = WindowsGetStringRawBuffer(langs, NULL);
    ULONG n = 0, i, len;
    HRESULT hr;

    TRACE("%lc, %s, %d, %p\n", delim, debugstr_hstring(langs), joined, mui);

    if (!mui) return E_POINTER;
    *mui = NULL;
    if (!s || !*s) return E_POINTER;
    len = (wcslen(s) + 2) * LOCALE_NAME_MAX_LENGTH;
    if (!(list = malloc(len * sizeof(WCHAR)))) return E_OUTOFMEMORY;
    while (*s)
    {
        for (i = 0; s[i] && s[i] != delim; i++) if (i < ARRAY_SIZE(tag) - 1) tag[i] = s[i];
        tag[min(i, ARRAY_SIZE(tag) - 1)] = 0;
        s += i;
        if (*s) s++;
        if (!tag[0] || !ResolveLocaleName(tag, name, ARRAY_SIZE(name)) || !name[0]) continue;
        for (p = list; p < list + n; p += wcslen(p) + 1) if (!wcsicmp(p, name)) break;
        if (p < list + n) continue;
        wcscpy(list + n, name);
        n += wcslen(name) + 1;
    }
    if (joined) for (i = len = 0; i < n; i++) if (list[i]) list[len++] = list[i];
    hr = WindowsCreateString(list, joined ? len : n, mui);
    free(list);
    return hr;
}
