/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
#ifndef NTDLL_MYOS_GFXSRV_H
#define NTDLL_MYOS_GFXSRV_H

#include "ntdll_myos_helpers.h"

int ntdll_gfxsrv_d3dkmt_shared_handle_in_range(HANDLE handle);
NTSTATUS ntdll_gfxsrv_d3dkmt_release_handle(HANDLE handle);
void ntdll_gfxsrv_process_exit(uint32_t pid);

#endif /* NTDLL_MYOS_GFXSRV_H */
