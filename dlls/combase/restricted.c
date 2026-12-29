/*
 * The texts that go with an error of the Windows Runtime.
 *
 * Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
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

/* Whoever finds an error leaves an object with its number and a text in the thread's error info; the one who gets the
 * number back takes the object from there and shows the text.  The rules are measured on Windows 11. */

#define COBJMACROS
#define WINOLEAUTAPI     /* the error info of a thread is kept in this library */
#include "objbase.h"
#include "oleauto.h"
#include "roapi.h"
#include "roerrorapi.h"
#include "restrictederrorinfo.h"
#include "winstring.h"

#include "combase_private.h"

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(combase);

#define MAX_TEXT 512    /* longer ones are cut */

static const GUID IID_language_error  = {0x04a2dbf3, 0xdf83, 0x116c, {0x09, 0x46, 0x08, 0x12, 0xab, 0xf6, 0xe0, 0x7d}};
static const GUID IID_language_error2 = {0x5746e5c4, 0x5b97, 0x424c, {0xb6, 0x20, 0x28, 0x22, 0x91, 0x57, 0x34, 0xdd}};

/* ILanguageExceptionErrorInfo2: the object of the language that threw */
struct language_error_vtbl
{
    HRESULT (WINAPI *QueryInterface)(void *iface, REFIID iid, void **out);
    ULONG (WINAPI *AddRef)(void *iface);
    ULONG (WINAPI *Release)(void *iface);
    HRESULT (WINAPI *GetLanguageException)(void *iface, IUnknown **exception);
    HRESULT (WINAPI *GetPreviousLanguageExceptionErrorInfo)(void *iface, void **previous);
    HRESULT (WINAPI *CapturePropagationContext)(void *iface, IUnknown *exception);
    HRESULT (WINAPI *GetPropagationContextHead)(void *iface, void **head);
};

struct error
{
    IRestrictedErrorInfo IRestrictedErrorInfo_iface;
    IErrorInfo IErrorInfo_iface;
    const struct language_error_vtbl *language_vtbl;
    IUnknown *marshal;
    LONG ref;
    HRESULT code;
    WCHAR *text;
    IUnknown *exception;
};

static UINT32 reporting_flags = RO_ERROR_REPORTING_USESETERRORINFO;

static WCHAR *system_text(HRESULT code)
{
    WCHAR *buffer = NULL, *ret;

    if (!FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL,
            code, 0, (WCHAR *)&buffer, 0, NULL))
        return wcsdup(L"");
    ret = wcsdup(buffer);
    LocalFree(buffer);
    return ret;
}

static HRESULT system_bstr(HRESULT code, BSTR *out)
{
    WCHAR *text = system_text(code);

    *out = text ? SysAllocString(text) : NULL;
    free(text);
    return *out ? S_OK : E_OUTOFMEMORY;
}

static inline struct error *impl_from_IRestrictedErrorInfo(IRestrictedErrorInfo *iface)
{
    return CONTAINING_RECORD(iface, struct error, IRestrictedErrorInfo_iface);
}

static HRESULT WINAPI restricted_QueryInterface(IRestrictedErrorInfo *iface, REFIID iid, void **out)
{
    struct error *error = impl_from_IRestrictedErrorInfo(iface);

    if (!out)
        return E_POINTER;
    if (IsEqualGUID(iid, &IID_IUnknown) || IsEqualGUID(iid, &IID_IRestrictedErrorInfo))
        *out = &error->IRestrictedErrorInfo_iface;
    else if (IsEqualGUID(iid, &IID_IErrorInfo))
        *out = &error->IErrorInfo_iface;
    else if (IsEqualGUID(iid, &IID_language_error) || IsEqualGUID(iid, &IID_language_error2))
        *out = &error->language_vtbl;
    else if (IsEqualGUID(iid, &IID_IMarshal) && error->marshal)
        return IUnknown_QueryInterface(error->marshal, iid, out);
    else
    {
        TRACE("%s is not there.\n", debugstr_guid(iid));
        *out = NULL;
        return E_NOINTERFACE;
    }
    IRestrictedErrorInfo_AddRef(iface);
    return S_OK;
}

static ULONG WINAPI restricted_AddRef(IRestrictedErrorInfo *iface)
{
    struct error *error = impl_from_IRestrictedErrorInfo(iface);

    return InterlockedIncrement(&error->ref);
}

static ULONG WINAPI restricted_Release(IRestrictedErrorInfo *iface)
{
    struct error *error = impl_from_IRestrictedErrorInfo(iface);
    ULONG ref = InterlockedDecrement(&error->ref);

    if (!ref)
    {
        if (error->exception)
            IUnknown_Release(error->exception);
        if (error->marshal)
            IUnknown_Release(error->marshal);
        free(error->text);
        free(error);
    }
    return ref;
}

static HRESULT WINAPI restricted_GetErrorDetails(IRestrictedErrorInfo *iface, BSTR *description, HRESULT *code,
        BSTR *restricted_description, BSTR *capability_sid)
{
    struct error *error = impl_from_IRestrictedErrorInfo(iface);
    HRESULT hr;

    TRACE("%p.\n", error);

    if (!description || !code || !restricted_description || !capability_sid)
        return E_INVALIDARG;
    *restricted_description = NULL;
    *capability_sid = NULL;
    *code = error->code;
    if (FAILED(hr = system_bstr(error->code, description)))
        return hr;
    if (!(*restricted_description = SysAllocString(error->text)))
    {
        SysFreeString(*description);
        *description = NULL;
        return E_OUTOFMEMORY;
    }
    return S_OK;
}

static HRESULT WINAPI restricted_GetReference(IRestrictedErrorInfo *iface, BSTR *reference)
{
    if (!reference)
        return E_INVALIDARG;
    *reference = NULL;
    return S_OK;
}

static const struct IRestrictedErrorInfoVtbl restricted_vtbl =
{
    restricted_QueryInterface,
    restricted_AddRef,
    restricted_Release,
    restricted_GetErrorDetails,
    restricted_GetReference,
};

static inline struct error *impl_from_IErrorInfo(IErrorInfo *iface)
{
    return CONTAINING_RECORD(iface, struct error, IErrorInfo_iface);
}

static HRESULT WINAPI errorinfo_QueryInterface(IErrorInfo *iface, REFIID iid, void **out)
{
    return IRestrictedErrorInfo_QueryInterface(&impl_from_IErrorInfo(iface)->IRestrictedErrorInfo_iface, iid, out);
}

static ULONG WINAPI errorinfo_AddRef(IErrorInfo *iface)
{
    return IRestrictedErrorInfo_AddRef(&impl_from_IErrorInfo(iface)->IRestrictedErrorInfo_iface);
}

static ULONG WINAPI errorinfo_Release(IErrorInfo *iface)
{
    return IRestrictedErrorInfo_Release(&impl_from_IErrorInfo(iface)->IRestrictedErrorInfo_iface);
}

static HRESULT WINAPI errorinfo_GetGUID(IErrorInfo *iface, GUID *guid)
{
    if (!guid)
        return E_INVALIDARG;
    memset(guid, 0, sizeof(*guid));
    return S_OK;
}

static HRESULT WINAPI errorinfo_GetSource(IErrorInfo *iface, BSTR *source)
{
    if (!source)
        return E_INVALIDARG;
    *source = NULL;
    return S_OK;
}

static HRESULT WINAPI errorinfo_GetDescription(IErrorInfo *iface, BSTR *description)
{
    if (!description)
        return E_INVALIDARG;
    return system_bstr(impl_from_IErrorInfo(iface)->code, description);
}

static HRESULT WINAPI errorinfo_GetHelpFile(IErrorInfo *iface, BSTR *file)
{
    if (!file)
        return E_INVALIDARG;
    *file = NULL;
    return S_OK;
}

static HRESULT WINAPI errorinfo_GetHelpContext(IErrorInfo *iface, DWORD *context)
{
    if (!context)
        return E_INVALIDARG;
    *context = 0;
    return S_OK;
}

static const struct IErrorInfoVtbl errorinfo_vtbl =
{
    errorinfo_QueryInterface,
    errorinfo_AddRef,
    errorinfo_Release,
    errorinfo_GetGUID,
    errorinfo_GetSource,
    errorinfo_GetDescription,
    errorinfo_GetHelpFile,
    errorinfo_GetHelpContext,
};

static inline struct error *impl_from_language(void *iface)
{
    return CONTAINING_RECORD(iface, struct error, language_vtbl);
}

static HRESULT WINAPI language_QueryInterface(void *iface, REFIID iid, void **out)
{
    return IRestrictedErrorInfo_QueryInterface(&impl_from_language(iface)->IRestrictedErrorInfo_iface, iid, out);
}

static ULONG WINAPI language_AddRef(void *iface)
{
    return IRestrictedErrorInfo_AddRef(&impl_from_language(iface)->IRestrictedErrorInfo_iface);
}

static ULONG WINAPI language_Release(void *iface)
{
    return IRestrictedErrorInfo_Release(&impl_from_language(iface)->IRestrictedErrorInfo_iface);
}

static HRESULT WINAPI language_GetLanguageException(void *iface, IUnknown **exception)
{
    struct error *error = impl_from_language(iface);

    if (!exception)
        return E_INVALIDARG;
    if ((*exception = error->exception))
        IUnknown_AddRef(*exception);
    return S_OK;
}

static HRESULT WINAPI language_GetPrevious(void *iface, void **previous)
{
    if (!previous)
        return E_INVALIDARG;
    *previous = NULL;
    return S_OK;
}

static HRESULT WINAPI language_CapturePropagationContext(void *iface, IUnknown *exception)
{
    return S_OK;
}

static const struct language_error_vtbl language_vtbl =
{
    language_QueryInterface,
    language_AddRef,
    language_Release,
    language_GetLanguageException,
    language_GetPrevious,
    language_CapturePropagationContext,
    language_GetPrevious,
};

static HRESULT error_create(HRESULT code, const WCHAR *text, UINT32 len, IUnknown *exception, struct error **out)
{
    struct error *error;

    if (!(error = calloc(1, sizeof(*error))))
        return E_OUTOFMEMORY;
    error->IRestrictedErrorInfo_iface.lpVtbl = &restricted_vtbl;
    error->IErrorInfo_iface.lpVtbl = &errorinfo_vtbl;
    error->language_vtbl = &language_vtbl;
    error->ref = 1;
    error->code = code;
    if (text && len)
    {
        if ((error->text = malloc((len + 1) * sizeof(*text))))
        {
            memcpy(error->text, text, len * sizeof(*text));
            error->text[len] = 0;
        }
    }
    else
        error->text = system_text(code);
    if (!error->text)
    {
        free(error);
        return E_OUTOFMEMORY;
    }
    if ((error->exception = exception))
        IUnknown_AddRef(exception);
    CoCreateFreeThreadedMarshaler((IUnknown *)&error->IRestrictedErrorInfo_iface, &error->marshal);
    *out = error;
    return S_OK;
}

/* Tells about errors in the log while somebody looks for one. */
static BOOL is_watched(void)
{
    static int watched = -1;
    WCHAR value[4];

    if (watched < 0)
        watched = GetEnvironmentVariableW(L"MYOS_EXC_TRACE", value, ARRAY_SIZE(value)) != 0;
    return watched;
}

static BOOL originate(HRESULT code, UINT32 len, const WCHAR *text, IUnknown *exception)
{
    struct error *error;

    if (SUCCEEDED(code))
        return FALSE;
    len = min(len, MAX_TEXT);
    if (is_watched())
    {
        static LONG shown;

        ERR("error %#lx: %s\n", code, debugstr_wn(text, len));
        if (InterlockedIncrement(&shown) <= 100)     /* and who found it */
        {
            void *frames[16];
            char line[16 * 18 + 8];
            USHORT i, n = RtlCaptureStackBackTrace(2, ARRAY_SIZE(frames), frames, NULL);
            int pos = 0;

            for (i = 0; i < n; i++) pos += sprintf(line + pos, " %p", frames[i]);
            line[pos] = 0;
            ERR("[ROERR-BT]%s\n", line);
        }
    }
    if (!(reporting_flags & RO_ERROR_REPORTING_USESETERRORINFO)
            || (reporting_flags & RO_ERROR_REPORTING_SUPPRESSSETERRORINFO))
        return TRUE;
    if (FAILED(error_create(code, text, len, exception, &error)))
        return FALSE;
    SetErrorInfo(0, &error->IErrorInfo_iface);
    IErrorInfo_Release(&error->IErrorInfo_iface);
    return TRUE;
}

static UINT32 text_length(UINT max_len, const WCHAR *text)
{
    if (!text)
        return 0;
    return wcsnlen(text, max_len ? min(max_len, MAX_TEXT) : MAX_TEXT);
}

/***********************************************************************
 *      RoOriginateError (combase.@)
 */
BOOL WINAPI RoOriginateError(HRESULT error, HSTRING message)
{
    UINT32 len;
    const WCHAR *text = WindowsGetStringRawBuffer(message, &len);

    TRACE("%#lx, %s.\n", error, debugstr_hstring(message));

    return originate(error, len, text, NULL);
}

/***********************************************************************
 *      RoOriginateErrorW (combase.@)
 */
BOOL WINAPI RoOriginateErrorW(HRESULT error, UINT max_len, const WCHAR *message)
{
    TRACE("%#lx, %u, %p.\n", error, max_len, message);

    return originate(error, text_length(max_len, message), message, NULL);
}

/***********************************************************************
 *      RoOriginateLanguageException (combase.@)
 */
BOOL WINAPI RoOriginateLanguageException(HRESULT error, HSTRING message, IUnknown *exception)
{
    UINT32 len;
    const WCHAR *text = WindowsGetStringRawBuffer(message, &len);

    TRACE("%#lx, %s, %p.\n", error, debugstr_hstring(message), exception);

    return originate(error, len, text, exception);
}

/***********************************************************************
 *      RoTransformError (combase.@)
 */
BOOL WINAPI RoTransformError(HRESULT old_error, HRESULT new_error, HSTRING message)
{
    UINT32 len;
    const WCHAR *text = WindowsGetStringRawBuffer(message, &len);

    TRACE("%#lx, %#lx, %s.\n", old_error, new_error, debugstr_hstring(message));

    if (old_error == new_error)
        return FALSE;
    if (SUCCEEDED(new_error))
    {
        SetErrorInfo(0, NULL);
        return TRUE;
    }
    return originate(new_error, len, text, NULL);
}

/***********************************************************************
 *      RoTransformErrorW (combase.@)
 */
BOOL WINAPI RoTransformErrorW(HRESULT old_error, HRESULT new_error, UINT max_len, const WCHAR *message)
{
    TRACE("%#lx, %#lx, %u, %p.\n", old_error, new_error, max_len, message);

    if (old_error == new_error)
        return FALSE;
    if (SUCCEEDED(new_error))
    {
        SetErrorInfo(0, NULL);
        return TRUE;
    }
    return originate(new_error, text_length(max_len, message), message, NULL);
}

/***********************************************************************
 *      GetRestrictedErrorInfo (combase.@)
 */
HRESULT WINAPI GetRestrictedErrorInfo(IRestrictedErrorInfo **info)
{
    IErrorInfo *error;
    HRESULT hr;

    TRACE("%p.\n", info);

    if (!info)
        return E_INVALIDARG;
    *info = NULL;
    if (GetErrorInfo(0, &error) != S_OK || !error)
        return S_FALSE;
    hr = IErrorInfo_QueryInterface(error, &IID_IRestrictedErrorInfo, (void **)info);
    IErrorInfo_Release(error);
    return SUCCEEDED(hr) ? S_OK : S_FALSE;
}

/***********************************************************************
 *      SetRestrictedErrorInfo (combase.@)
 */
HRESULT WINAPI SetRestrictedErrorInfo(IRestrictedErrorInfo *info)
{
    IErrorInfo *error = NULL;
    HRESULT hr;

    TRACE("%p.\n", info);

    if (info && FAILED(hr = IRestrictedErrorInfo_QueryInterface(info, &IID_IErrorInfo, (void **)&error)))
        return hr;
    hr = SetErrorInfo(0, error);
    if (error)
        IErrorInfo_Release(error);
    return hr;
}

/***********************************************************************
 *      RoGetMatchingRestrictedErrorInfo (combase.@)
 */
HRESULT WINAPI RoGetMatchingRestrictedErrorInfo(HRESULT error, IRestrictedErrorInfo **info)
{
    BSTR description, text, sid;
    struct error *object;
    HRESULT hr, code;

    TRACE("%#lx, %p.\n", error, info);

    if (!info)
        return E_INVALIDARG;
    *info = NULL;
    if (SUCCEEDED(error))
        return E_UNEXPECTED;
    if (GetRestrictedErrorInfo(info) == S_OK)
    {
        if (SUCCEEDED(IRestrictedErrorInfo_GetErrorDetails(*info, &description, &code, &text, &sid)))
        {
            SysFreeString(description);
            SysFreeString(text);
            SysFreeString(sid);
            if (code == error)
                return S_OK;
        }
        IRestrictedErrorInfo_Release(*info);
        *info = NULL;
    }
    if (SUCCEEDED(hr = error_create(error, NULL, 0, NULL, &object)))
        *info = &object->IRestrictedErrorInfo_iface;
    return hr;
}

/***********************************************************************
 *      RoCaptureErrorContext (combase.@)
 */
HRESULT WINAPI RoCaptureErrorContext(HRESULT error)
{
    TRACE("%#lx.\n", error);
    return S_OK;
}

/***********************************************************************
 *      RoClearError (combase.@)
 */
void WINAPI RoClearError(void)
{
    TRACE(".\n");
    SetErrorInfo(0, NULL);
}

/***********************************************************************
 *      RoReportUnhandledError (combase.@)
 */
HRESULT WINAPI RoReportUnhandledError(IRestrictedErrorInfo *info)
{
    BSTR description, text, sid;
    HRESULT code;

    if (info && SUCCEEDED(IRestrictedErrorInfo_GetErrorDetails(info, &description, &code, &text, &sid)))
    {
        ERR("error %#lx: %s\n", code, debugstr_w(text));
        SysFreeString(description);
        SysFreeString(text);
        SysFreeString(sid);
    }
    return S_OK;
}

/***********************************************************************
 *      RoReportFailedDelegate (combase.@)
 */
HRESULT WINAPI RoReportFailedDelegate(IUnknown *delegate, IRestrictedErrorInfo *info)
{
    TRACE("%p, %p.\n", delegate, info);
    return RoReportUnhandledError(info);
}

/***********************************************************************
 *      IsErrorPropagationEnabled (combase.@)
 */
BOOL WINAPI IsErrorPropagationEnabled(void)
{
    return FALSE;
}

/***********************************************************************
 *      RoSetErrorReportingFlags (combase.@)
 */
HRESULT WINAPI RoSetErrorReportingFlags(UINT32 flags)
{
    TRACE("%#x.\n", flags);

    if (flags & ~(RO_ERROR_REPORTING_SUPPRESSEXCEPTIONS | RO_ERROR_REPORTING_FORCEEXCEPTIONS
            | RO_ERROR_REPORTING_USESETERRORINFO | RO_ERROR_REPORTING_SUPPRESSSETERRORINFO))
        return E_INVALIDARG;
    reporting_flags = flags;
    return S_OK;
}

/***********************************************************************
 *      RoGetErrorReportingFlags (combase.@)
 */
HRESULT WINAPI RoGetErrorReportingFlags(UINT32 *flags)
{
    TRACE("%p.\n", flags);

    if (!flags)
        return E_POINTER;
    *flags = reporting_flags;
    return S_OK;
}
