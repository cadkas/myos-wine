/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
#ifndef NTDLL_MYOS_TRANSACTION_H
#define NTDLL_MYOS_TRANSACTION_H

#include "ntdll_myos_helpers.h"

int ntdll_transaction_handle_in_range(HANDLE handle);
int ntdll_transaction_is_handle(HANDLE handle);
NTSTATUS ntdll_transaction_close_handle(HANDLE handle);
NTSTATUS ntdll_transaction_duplicate_handle(HANDLE source, HANDLE *dest);
int ntdll_transaction_get_handle_inherit(HANDLE handle, int *inherit_out);
NTSTATUS ntdll_transaction_set_handle_inherit(HANDLE handle, int inherit);
int ntdll_transaction_get_nt_name(HANDLE handle, WCHAR *buffer, ULONG buffer_chars);
ULONG ntdll_transaction_get_handle_count(HANDLE handle);
NTSTATUS ntdll_transaction_make_temporary(HANDLE handle);
const WCHAR *ntdll_transaction_get_type_name(HANDLE handle);
NTSTATUS ntdll_transaction_require_active(HANDLE transaction_handle);
uintptr_t ntdll_transaction_get_key(HANDLE transaction_handle);
NTSTATUS ntdll_transaction_add_external_ref(HANDLE transaction_handle, uintptr_t *tx_key_out);
NTSTATUS ntdll_transaction_release_external_ref(uintptr_t tx_key);

#endif
