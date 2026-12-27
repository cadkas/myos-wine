/*
 * Trusted Platform Module Base Services
 *
 * Copyright 2021 Alex Henrie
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

#include "windef.h"
#include "tbs.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(tbs);

TBS_RESULT WINAPI Tbsi_Context_Create(const TBS_CONTEXT_PARAMS *params, TBS_HCONTEXT *out)
{
    FIXME("(%p, %p) stub\n", params, out);
    return TBS_E_TPM_NOT_FOUND;
}

TBS_RESULT WINAPI Tbsi_GetDeviceInfo(UINT32 size, void *info)
{
    FIXME("(%u, %p) stub\n", size, info);
    return TBS_E_TPM_NOT_FOUND;
}

/* MyOS (0168): there is no TPM for programs, so nobody can have a context either */

TBS_RESULT WINAPI Tbsip_Context_Close(TBS_HCONTEXT context)
{
    TRACE("(%p)\n", context);
    return TBS_E_INVALID_CONTEXT;
}

TBS_RESULT WINAPI Tbsip_Cancel_Commands(TBS_HCONTEXT context)
{
    TRACE("(%p)\n", context);
    return TBS_E_INVALID_CONTEXT;
}

TBS_RESULT WINAPI Tbsip_Submit_Command(TBS_HCONTEXT context, UINT32 locality, UINT32 priority, const BYTE *command,
        UINT32 command_size, BYTE *result, UINT32 *result_size)
{
    TRACE("(%p, %u, %u, %p, %u, %p, %p)\n", context, locality, priority, command, command_size, result, result_size);
    return TBS_E_INVALID_CONTEXT;
}

TBS_RESULT WINAPI Tbsi_Physical_Presence_Command(TBS_HCONTEXT context, const BYTE *in, UINT32 in_size, BYTE *out, UINT32 *out_size)
{
    TRACE("(%p, %p, %u, %p, %p)\n", context, in, in_size, out, out_size);
    return TBS_E_INVALID_CONTEXT;
}

TBS_RESULT WINAPI Tbsi_Get_OwnerAuth(TBS_HCONTEXT context, UINT32 type, BYTE *out, UINT32 *size)
{
    TRACE("(%p, %u, %p, %p)\n", context, type, out, size);
    return TBS_E_INVALID_CONTEXT;
}

TBS_RESULT WINAPI Tbsi_Get_TCG_Log(TBS_HCONTEXT context, BYTE *out, UINT32 *size)
{
    TRACE("(%p, %p, %p)\n", context, out, size);
    return TBS_E_INVALID_CONTEXT;
}

TBS_RESULT WINAPI Tbsi_Get_TCG_Log_Ex(UINT32 type, BYTE *out, UINT32 *size)
{
    TRACE("(%u, %p, %p)\n", type, out, size);
    return TBS_E_TPM_NOT_FOUND;
}

TBS_RESULT WINAPI Tbsi_Create_Windows_Key(UINT32 key)
{
    TRACE("(%#x)\n", key);
    return TBS_E_TPM_NOT_FOUND;
}

TBS_RESULT WINAPI Tbsi_Revoke_Attestation(void)
{
    TRACE("()\n");
    return TBS_E_TPM_NOT_FOUND;
}

HRESULT WINAPI GetDeviceID(BYTE *out, UINT32 size, UINT32 *used, BOOL *tpm)
{
    FIXME("(%p, %u, %p, %p) stub\n", out, size, used, tpm);
    return E_NOTIMPL;
}

HRESULT WINAPI GetDeviceIDString(WCHAR *out, UINT32 size, UINT32 *used, BOOL *tpm)
{
    FIXME("(%p, %u, %p, %p) stub\n", out, size, used, tpm);
    return E_NOTIMPL;
}
