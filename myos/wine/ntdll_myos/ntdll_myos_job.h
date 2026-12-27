/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
#ifndef NTDLL_MYOS_JOB_H
#define NTDLL_MYOS_JOB_H

#include "ntdll_myos_helpers.h"

int ntdll_job_handle_in_range(HANDLE handle);
int ntdll_job_is_handle(HANDLE handle);
NTSTATUS ntdll_job_close_handle(HANDLE handle);
NTSTATUS ntdll_job_duplicate_handle(HANDLE source, HANDLE *dest, int inherit);
int ntdll_job_get_handle_inherit(HANDLE handle, int *inherit_out);
NTSTATUS ntdll_job_set_handle_inherit(HANDLE handle, int inherit);
int ntdll_job_get_nt_name(HANDLE handle, WCHAR *buffer, ULONG buffer_chars);
ULONG ntdll_job_get_handle_count(HANDLE handle);
NTSTATUS ntdll_job_make_temporary(HANDLE handle);
int ntdll_job_get_wait_handle(HANDLE handle, HANDLE *mapped_handle);

#endif
