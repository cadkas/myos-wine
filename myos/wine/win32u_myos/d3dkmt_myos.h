/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
#ifndef MYOS_WIN32U_D3DKMT_MYOS_H
#define MYOS_WIN32U_D3DKMT_MYOS_H

#include "windef.h"
#include "wine/server.h"

unsigned int myos_d3dkmt_server_call( struct __server_request_info *info );
int myos_d3dkmt_handle_to_fd( HANDLE handle, unsigned int access, int *fd, unsigned int *options );
void myos_d3dkmt_object_release( HANDLE handle );
int myos_d3dkmt_init( void );
void myos_d3dkmt_reset( void );

#endif
