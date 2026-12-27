/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* wine/server.h — MyOS server shim for Wine win32u
 *
 * Provides the SERVER_START_REQ / SERVER_END_REQ infrastructure that
 * Wine's win32u code uses. Win32/User/GDI/session state is still native
 * MyOS state owned by win32srv plus server_shim.c; the real wineserver
 * backend is used by NTDLL for process/handle requests, not by this win32u
 * session path unless explicitly forced for diagnostics.
 */
#ifndef __WINE_WINE_SERVER_H
#define __WINE_WINE_SERVER_H

#include <stdint.h>
#include <string.h>
#include <windef.h>
#include <winbase.h>
#include <winternl.h>
#include "wine/server_protocol.h"

/* ========================================================================
 * Core types
 * ======================================================================== */

#define __SERVER_MAX_DATA 5

struct __server_iovec
{
    const void  *ptr;
    data_size_t  size;
};

struct __server_request_info
{
    union
    {
        union generic_request  req;
        union generic_reply    reply;
    } u;
    unsigned int          data_count;
    void                 *reply_data;
    struct __server_iovec data[__SERVER_MAX_DATA];
};

/* ========================================================================
 * wine_server_call — dispatches to the MyOS win32srv/session shim
 * ======================================================================== */

#ifndef MYOS_WINE_SERVER_BACKEND_WINESERVER
#define MYOS_WINE_SERVER_BACKEND_WINESERVER 0
#endif

extern unsigned int __cdecl myos_wineserver_transport_call( void *req_ptr );
extern unsigned int __cdecl wine_server_call( void *req_ptr );

/* the same, and the answer becomes the thread's last error when it is one */
static inline unsigned int wine_server_call_err( void *req_ptr )
{
    unsigned int res = wine_server_call( req_ptr );
    if (res) RtlSetLastWin32Error( RtlNtStatusToDosError( res ) );
    return res;
}

/* ========================================================================
 * Inline helpers
 * ======================================================================== */

static inline data_size_t wine_server_reply_size( const void *reply )
{
    return ((const struct reply_header *)reply)->reply_size;
}

static inline void wine_server_add_data( void *req_ptr, const void *ptr, data_size_t size )
{
    struct __server_request_info *req = (struct __server_request_info *)req_ptr;
    if (size)
    {
        req->data[req->data_count].ptr = ptr;
        req->data[req->data_count++].size = size;
        req->u.req.request_header.request_size += size;
    }
}

static inline void wine_server_set_reply( void *req_ptr, void *ptr, data_size_t max_size )
{
    struct __server_request_info *req = (struct __server_request_info *)req_ptr;
    req->reply_data = ptr;
    req->u.req.request_header.reply_size = max_size;
}

/* ========================================================================
 * SERVER_START_REQ / SERVER_END_REQ macros
 * ======================================================================== */

#define SERVER_START_REQ(type) \
    do { \
        struct __server_request_info __req; \
        struct type##_request * const req = &__req.u.req.type##_request; \
        const struct type##_reply * const reply = &__req.u.reply.type##_reply; \
        memset( req, 0, sizeof(*req) ); \
        __req.u.req.request_header.req = REQ_##type; \
        __req.data_count = 0; \
        __req.reply_data = (void *)0; \
        (void)reply; \
        do

#define SERVER_END_REQ \
        while(0); \
    } while(0)

/* ========================================================================
 * Handle conversion helpers
 * ======================================================================== */

static inline obj_handle_t wine_server_obj_handle( HANDLE handle )
{
    if ((int)(INT_PTR)handle != (INT_PTR)handle) return 0xfffffff0;
    return (INT_PTR)handle;
}

static inline user_handle_t wine_server_user_handle( HANDLE handle )
{
    return (UINT_PTR)handle;
}

static inline HANDLE wine_server_ptr_handle( obj_handle_t handle )
{
    return (HANDLE)(INT_PTR)(int)handle;
}

static inline client_ptr_t wine_server_client_ptr( const void *ptr )
{
    return (client_ptr_t)(ULONG_PTR)ptr;
}

static inline void *wine_server_get_ptr( client_ptr_t ptr )
{
    return (void *)(ULONG_PTR)ptr;
}

/* Rectangle conversion */
static inline RECT wine_server_get_rect( struct rectangle rect )
{
    RECT r;
    r.left = rect.left;
    r.top = rect.top;
    r.right = rect.right;
    r.bottom = rect.bottom;
    return r;
}

static inline struct rectangle wine_server_rectangle( RECT rect )
{
    struct rectangle r;
    r.left = rect.left;
    r.top = rect.top;
    r.right = rect.right;
    r.bottom = rect.bottom;
    return r;
}

/* FD helpers — not used on MyOS */
#ifdef WINE_UNIX_LIB
extern int __cdecl myos_wine_server_fd_to_handle( int fd, unsigned int access,
                                                  unsigned int attr, HANDLE *handle );
extern int __cdecl myos_wine_server_handle_to_fd( HANDLE handle, unsigned int access,
                                                  int *unix_fd, unsigned int *options );

static inline int wine_server_fd_to_handle( int fd, unsigned int access,
                                             unsigned int attr, HANDLE *handle )
{
    return myos_wine_server_fd_to_handle( fd, access, attr, handle );
}

static inline int wine_server_handle_to_fd( HANDLE handle, unsigned int access,
                                             int *unix_fd, unsigned int *options )
{
    return myos_wine_server_handle_to_fd( handle, access, unix_fd, options );
}
#else
static inline int wine_server_fd_to_handle( int fd, unsigned int access,
                                             unsigned int attr, HANDLE *handle )
{
    (void)fd; (void)access; (void)attr; (void)handle;
    return 0xC0000002; /* STATUS_NOT_IMPLEMENTED */
}

static inline int wine_server_handle_to_fd( HANDLE handle, unsigned int access,
                                             int *unix_fd, unsigned int *options )
{
    (void)handle; (void)access; (void)unix_fd; (void)options;
    return 0xC0000002; /* STATUS_NOT_IMPLEMENTED */
}
#endif

static inline void wine_server_release_fd( HANDLE handle, int unix_fd )
{
    (void)handle; (void)unix_fd;
}

/* Send fds through the MyOS wineserver transport for the real-server backend. */
extern int __cdecl myos_wine_server_runtime_send_fd( unsigned int server_tid, int fd );

static inline void wine_server_send_fd( int fd )
{
    myos_wine_server_runtime_send_fd( 0, fd );
}

#endif /* __WINE_WINE_SERVER_H */
