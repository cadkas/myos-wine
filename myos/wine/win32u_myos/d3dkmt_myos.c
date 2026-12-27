/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "windef.h"
#include "winbase.h"
#include "win32u_private.h"
#include "wine/server.h"
#include "wine/vulkan_driver.h"
#include "d3dkmt_myos.h"
#include "gfxsrv_proto.h"

#ifndef STATUS_SUCCESS
#define STATUS_SUCCESS ((NTSTATUS)0x00000000)
#endif
#ifndef STATUS_INVALID_PARAMETER
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000D)
#endif
#ifndef STATUS_INVALID_HANDLE
#define STATUS_INVALID_HANDLE ((NTSTATUS)0xC0000008)
#endif
#ifndef STATUS_NOT_IMPLEMENTED
#define STATUS_NOT_IMPLEMENTED ((NTSTATUS)0xC0000002)
#endif

#define MYOS_VIRGL_MEMORY_BYTES (512ull * 1024ull * 1024ull)

typedef struct
{
    uint32_t flags;
    uint32_t capset_id;
    uint32_t capset_version;
    uint32_t capset_size;
    uint32_t scanout_width;
    uint32_t scanout_height;
    uint32_t max_submit_size;
} myos_gpu3d_info_t;

#define MYOS_GPU3D_INFO_DEVICE_PRESENT 0x00000001u
#define MYOS_GPU3D_INFO_VIRGL_ENABLED  0x00000004u
#define MYOS_GPU3D_INFO_DEVICE_FAILED  0x00000100u

__declspec(dllimport) int myos_gpu3d_query( myos_gpu3d_info_t *info );
__declspec(dllimport) int myos_get_pid( void );
__declspec(dllimport) int myos_thread_self( void );
__declspec(dllimport) void myos_task_sleep( uint32_t ticks );
__declspec(dllimport) void myos_task_yield( void );
__declspec(dllimport) int myos_msgq_create( const char *name );
__declspec(dllimport) int myos_msgq_open( const char *name );
__declspec(dllimport) int myos_msgq_send( int qid, uint32_t type, const void *data, uint32_t size );
__declspec(dllimport) int myos_msgq_try_recv( int qid, uint32_t type_filter,
                                              void *buf, uint32_t max_size,
                                              uint32_t *out_type, uint32_t *out_sender );
__declspec(dllimport) int myos_msgq_close( int qid );
__declspec(dllimport) int myos_handle_wrap( int type, int id );
__declspec(dllimport) int myos_handle_close( int handle );
__declspec(dllimport) int myos_wait_single( int handle, int timeout_ms );

typedef struct
{
    int srv_qid;
    int clt_qid;
    int ready;
    uint32_t client_id;
    int wait_handle;          /* kernel handle of clt_qid: wakes a waiter when a reply arrives */
} gfxsrv_client_state_t;

static volatile int gfxsrv_client_lock_word;
static volatile uint32_t gfxsrv_next_req_id = 1;
static gfxsrv_client_state_t gfxsrv_client = { -1, -1, 0, 0, 0 };

static void gfxsrv_client_lock( void )
{
    while (__sync_lock_test_and_set( &gfxsrv_client_lock_word, 1 ))
        myos_task_yield();
}

static void gfxsrv_client_unlock( void )
{
    __sync_lock_release( &gfxsrv_client_lock_word );
}

static uint32_t gfxsrv_alloc_req_id( void )
{
    return (uint32_t)__atomic_add_fetch( &gfxsrv_next_req_id, 1, __ATOMIC_SEQ_CST );
}

static uint32_t gfxsrv_current_client_id( void )
{
    uint32_t tid = (uint32_t)myos_thread_self();
    return tid ? tid : myos_get_pid();
}

static void gfxsrv_append_uint( char *buf, int *pos, int max, uint32_t value )
{
    char tmp[16];
    int n = 0;

    if (value == 0) tmp[n++] = '0';
    while (value)
    {
        tmp[n++] = (char)('0' + (value % 10u));
        value /= 10u;
    }
    while (n-- > 0 && *pos < max - 1)
        buf[(*pos)++] = tmp[n];
}

static void gfxsrv_build_client_qname( char *buf, int max, uint32_t client_id )
{
    const char *prefix = GFXSRV_CLIENT_QPREFIX;
    int pos = 0;

    while (*prefix && pos < max - 1)
        buf[pos++] = *prefix++;
    gfxsrv_append_uint( buf, &pos, max, client_id );
    buf[pos] = 0;
}

static void gfxsrv_drop_transport_locked( void )
{
    if (gfxsrv_client.wait_handle > 0)
    {
        myos_handle_close( gfxsrv_client.wait_handle );
        gfxsrv_client.wait_handle = 0;
    }
    if (gfxsrv_client.clt_qid >= 0)
    {
        myos_msgq_close( gfxsrv_client.clt_qid );
        gfxsrv_client.clt_qid = -1;
    }
    if (gfxsrv_client.srv_qid >= 0)
    {
        myos_msgq_close( gfxsrv_client.srv_qid );
        gfxsrv_client.srv_qid = -1;
    }
    gfxsrv_client.ready = 0;
}

static int gfxsrv_recv_reply_locked( uint32_t req_id, gfxsrv_reply_t *reply, int spins )
{
    int i;

    for (i = 0; i < spins; i++)
    {
        gfxsrv_reply_t tmp;
        uint32_t type = 0, sender = 0;
        int got = myos_msgq_try_recv( gfxsrv_client.clt_qid, GFXSRV_MSG_REPLY,
                                      &tmp, sizeof(tmp), &type, &sender );
        (void)sender;
        if (got < 0) return -1;
        if (got > 0 && type == GFXSRV_MSG_REPLY)
        {
            if (tmp.req_id != req_id) continue;
            if (reply) *reply = tmp;
            return 1;
        }
        /* wait on the reply queue (wakes when the reply arrives) instead of a 10-ms sleep per
         * check: a request took 10-20 ms although GFXSRV answers in microseconds */
        if (gfxsrv_client.wait_handle <= 0)
            gfxsrv_client.wait_handle = myos_handle_wrap( 9 /* MYOS_HANDLE_TYPE_MSGQ */, gfxsrv_client.clt_qid );
        if (gfxsrv_client.wait_handle > 0) myos_wait_single( gfxsrv_client.wait_handle, 10 );
        else myos_task_sleep( 1 );
    }
    return 0;
}

static int gfxsrv_client_init_locked( void )
{
    gfxsrv_request_t req;
    gfxsrv_reply_t reply;
    char qname[32];
    int i;

    if (gfxsrv_client.ready) return 1;
    gfxsrv_drop_transport_locked();

    gfxsrv_client.client_id = gfxsrv_current_client_id();
    gfxsrv_build_client_qname( qname, sizeof(qname), gfxsrv_client.client_id );
    gfxsrv_client.clt_qid = myos_msgq_create( qname );
    if (gfxsrv_client.clt_qid < 0) goto failed;

    for (i = 0; i < 200; i++)
    {
        gfxsrv_client.srv_qid = myos_msgq_open( GFXSRV_SERVER_QNAME );
        if (gfxsrv_client.srv_qid >= 0) break;
        myos_task_sleep( 1 );
    }
    if (gfxsrv_client.srv_qid < 0) goto failed;

    memset( &req, 0, sizeof(req) );
    req.op = GFXSRV_OP_PING;
    req.req_id = gfxsrv_alloc_req_id();
    req.client_pid = gfxsrv_client.client_id;
    req.owner_pid = (uint32_t)myos_get_pid();
    if (myos_msgq_send( gfxsrv_client.srv_qid, GFXSRV_MSG_REQUEST, &req, sizeof(req) ) < 0)
        goto failed;
    if (gfxsrv_recv_reply_locked( req.req_id, &reply, 500 ) != 1 ||
        reply.status != GFXSRV_STATUS_SUCCESS)
        goto failed;

    gfxsrv_client.ready = 1;
    return 1;

failed:
    gfxsrv_drop_transport_locked();
    return 0;
}

static int gfxsrv_request_reply( gfxsrv_request_t *req, gfxsrv_reply_t *reply )
{
    int ok = 0;

    if (!req || !reply) return 0;

    gfxsrv_client_lock();
    if (gfxsrv_client_init_locked())
    {
        req->req_id = gfxsrv_alloc_req_id();
        req->client_pid = gfxsrv_client.client_id;
        req->owner_pid = (uint32_t)myos_get_pid();
        if (myos_msgq_send( gfxsrv_client.srv_qid, GFXSRV_MSG_REQUEST, req, sizeof(*req) ) >= 0 &&
            gfxsrv_recv_reply_locked( req->req_id, reply, 1000 ) == 1)
            ok = 1;
        else
            gfxsrv_drop_transport_locked();
    }
    gfxsrv_client_unlock();
    return ok;
}

static int gfxsrv_set_request_data( gfxsrv_request_t *req, const void *data, data_size_t size )
{
    if (!req) return 0;
    if (size > GFXSRV_DATA_SIZE) return 0;
    req->data_size = size;
    if (size && data) memcpy( req->data, data, size );
    return 1;
}

static int gfxsrv_set_attr_name( gfxsrv_request_t *req, const struct object_attributes *attr,
                                 data_size_t attr_size )
{
    const unsigned char *name;
    data_size_t payload_size;

    if (!req) return 0;
    req->data_size = 0;
    if (!attr || attr_size < sizeof(*attr) || !attr->name_len) return 1;
    if (attr->sd_len > attr_size - sizeof(*attr)) return 0;
    payload_size = attr_size - sizeof(*attr) - attr->sd_len;
    if (attr->name_len > payload_size) return 0;
    if (attr->name_len > GFXSRV_DATA_SIZE) return 0;
    name = (const unsigned char *)(attr + 1) + attr->sd_len;
    req->data_size = attr->name_len;
    memcpy( req->data, name, attr->name_len );
    return 1;
}

static data_size_t gfxsrv_data_chunk_size( data_size_t size, data_size_t offset )
{
    data_size_t remaining;

    if (offset >= size) return 0;
    remaining = size - offset;
    return remaining > GFXSRV_DATA_SIZE ? GFXSRV_DATA_SIZE : remaining;
}

static int gfxsrv_d3dkmt_release_raw_handle( obj_handle_t handle )
{
    gfxsrv_request_t req;
    gfxsrv_reply_t rep;

    if (!handle) return 1;
    memset( &req, 0, sizeof(req) );
    memset( &rep, 0, sizeof(rep) );
    req.op = GFXSRV_OP_D3DKMT_OBJECT_RELEASE;
    req.u.object_release.handle = handle;
    return gfxsrv_request_reply( &req, &rep );
}

static int gfxsrv_d3dkmt_write_runtime_chunks( unsigned int type, d3dkmt_handle_t global,
                                               obj_handle_t handle, const unsigned char *data,
                                               data_size_t size, data_size_t offset,
                                               unsigned int *status )
{
    if (!status) return 0;
    if (size && !data)
    {
        *status = STATUS_INVALID_PARAMETER;
        return 1;
    }
    while (offset < size)
    {
        gfxsrv_request_t req;
        gfxsrv_reply_t rep;
        data_size_t chunk = gfxsrv_data_chunk_size( size, offset );

        memset( &req, 0, sizeof(req) );
        memset( &rep, 0, sizeof(rep) );
        req.op = GFXSRV_OP_D3DKMT_RUNTIME_WRITE;
        req.u.runtime_chunk.type = type;
        req.u.runtime_chunk.global = global;
        req.u.runtime_chunk.handle = handle;
        req.u.runtime_chunk.offset = offset;
        if (!gfxsrv_set_request_data( &req, data + offset, chunk ))
        {
            *status = STATUS_INVALID_PARAMETER;
            return 1;
        }
        if (!gfxsrv_request_reply( &req, &rep )) return 0;
        if (rep.status != STATUS_SUCCESS)
        {
            *status = rep.status;
            return 1;
        }
        offset += chunk;
    }
    *status = STATUS_SUCCESS;
    return 1;
}

static int gfxsrv_d3dkmt_read_runtime_chunks( unsigned int type, d3dkmt_handle_t global,
                                              obj_handle_t handle, unsigned char *data,
                                              data_size_t capacity, data_size_t total_size,
                                              data_size_t *offset, unsigned int *status )
{
    if (!offset || !status) return 0;
    if (capacity && !data)
    {
        *status = STATUS_INVALID_PARAMETER;
        return 1;
    }
    while (*offset < capacity && *offset < total_size)
    {
        gfxsrv_request_t req;
        gfxsrv_reply_t rep;
        data_size_t chunk;

        memset( &req, 0, sizeof(req) );
        memset( &rep, 0, sizeof(rep) );
        req.op = GFXSRV_OP_D3DKMT_RUNTIME_READ;
        req.u.runtime_chunk.type = type;
        req.u.runtime_chunk.global = global;
        req.u.runtime_chunk.handle = handle;
        req.u.runtime_chunk.offset = *offset;
        if (!gfxsrv_request_reply( &req, &rep )) return 0;
        if (rep.status != STATUS_SUCCESS)
        {
            *status = rep.status;
            return 1;
        }
        if (!rep.data_size)
        {
            *status = STATUS_INVALID_PARAMETER;
            return 1;
        }
        chunk = rep.data_size;
        if (chunk > capacity - *offset) chunk = capacity - *offset;
        if (chunk > total_size - *offset) chunk = total_size - *offset;
        memcpy( data + *offset, rep.data, chunk );
        *offset += chunk;
    }
    *status = STATUS_SUCCESS;
    return 1;
}

static int gfxsrv_d3dkmt_server_call( struct __server_request_info *info, unsigned int *status )
{
    gfxsrv_request_t req;
    gfxsrv_reply_t rep;

    if (!info || !status) return 0;
    memset( &req, 0, sizeof(req) );
    memset( &rep, 0, sizeof(rep) );

    switch (info->u.req.request_header.req)
    {
    case REQ_d3dkmt_object_create:
    {
        struct d3dkmt_object_create_request *r = &info->u.req.d3dkmt_object_create_request;
        struct d3dkmt_object_create_reply *reply = &info->u.reply.d3dkmt_object_create_reply;
        const unsigned char *data = NULL;
        data_size_t data_size = 0;
        data_size_t first_size;

        req.op = GFXSRV_OP_D3DKMT_OBJECT_CREATE;
        req.u.object_create.type = r->type;
        req.u.object_create.fd = r->fd;
        req.u.object_create.value = r->value;
        if (info->data_count)
        {
            data = info->data[0].ptr;
            data_size = info->data[0].size;
            if (data_size && !data)
            {
                *status = STATUS_INVALID_PARAMETER;
                return 1;
            }
        }
        first_size = gfxsrv_data_chunk_size( data_size, 0 );
        req.u.object_create.runtime_size = data_size;
        if (!gfxsrv_set_request_data( &req, data, first_size ))
        {
            *status = STATUS_INVALID_PARAMETER;
            return 1;
        }
        if (!gfxsrv_request_reply( &req, &rep )) return 0;
        if (rep.status == STATUS_SUCCESS)
        {
            reply->global = rep.u.object_create.global;
            reply->handle = rep.u.object_create.handle;
            if (data_size > first_size)
            {
                unsigned int chunk_status = STATUS_SUCCESS;

                if (!gfxsrv_d3dkmt_write_runtime_chunks( r->type, rep.u.object_create.global,
                                                         rep.u.object_create.handle, data,
                                                         data_size, first_size, &chunk_status ))
                {
                    (void)gfxsrv_d3dkmt_release_raw_handle( rep.u.object_create.handle );
                    return 0;
                }
                if (chunk_status != STATUS_SUCCESS)
                {
                    (void)gfxsrv_d3dkmt_release_raw_handle( rep.u.object_create.handle );
                    *status = chunk_status;
                    return 1;
                }
            }
        }
        *status = rep.status;
        return 1;
    }
    case REQ_d3dkmt_object_update:
    {
        struct d3dkmt_object_update_request *r = &info->u.req.d3dkmt_object_update_request;
        const unsigned char *data = NULL;
        data_size_t data_size = 0;
        data_size_t first_size;

        req.op = GFXSRV_OP_D3DKMT_OBJECT_UPDATE;
        req.u.object_update.type = r->type;
        req.u.object_update.global = r->global;
        if (info->data_count)
        {
            data = info->data[0].ptr;
            data_size = info->data[0].size;
            if (data_size && !data)
            {
                *status = STATUS_INVALID_PARAMETER;
                return 1;
            }
        }
        first_size = gfxsrv_data_chunk_size( data_size, 0 );
        req.u.object_update.runtime_size = data_size;
        if (!gfxsrv_set_request_data( &req, data, first_size ))
        {
            *status = STATUS_INVALID_PARAMETER;
            return 1;
        }
        if (!gfxsrv_request_reply( &req, &rep )) return 0;
        if (rep.status == STATUS_SUCCESS && data_size > first_size)
        {
            if (!gfxsrv_d3dkmt_write_runtime_chunks( r->type, r->global, 0, data,
                                                     data_size, first_size, status ))
                return 0;
            if (*status != STATUS_SUCCESS)
                return 1;
        }
        *status = rep.status;
        return 1;
    }
    case REQ_d3dkmt_object_query:
    {
        struct d3dkmt_object_query_request *r = &info->u.req.d3dkmt_object_query_request;
        struct d3dkmt_object_query_reply *reply = &info->u.reply.d3dkmt_object_query_reply;

        req.op = GFXSRV_OP_D3DKMT_OBJECT_QUERY;
        req.u.object_query.type = r->type;
        req.u.object_query.global = r->global;
        req.u.object_query.handle = r->handle;
        if (!gfxsrv_request_reply( &req, &rep )) return 0;
        if (rep.status == STATUS_SUCCESS)
            reply->runtime_size = rep.u.object_query.runtime_size;
        *status = rep.status;
        return 1;
    }
    case REQ_d3dkmt_object_open:
    {
        struct d3dkmt_object_open_request *r = &info->u.req.d3dkmt_object_open_request;
        struct d3dkmt_object_open_reply *reply = &info->u.reply.d3dkmt_object_open_reply;
        data_size_t capacity = info->u.req.request_header.reply_size;
        data_size_t copy_size = 0;

        req.op = GFXSRV_OP_D3DKMT_OBJECT_OPEN;
        req.u.object_open.type = r->type;
        req.u.object_open.global = r->global;
        req.u.object_open.handle = r->handle;
        if (!gfxsrv_request_reply( &req, &rep )) return 0;
        if (rep.status == STATUS_SUCCESS)
        {
            reply->global = rep.u.object_open.global;
            reply->handle = rep.u.object_open.handle;
            reply->runtime_size = rep.u.object_open.runtime_size;
            if (info->reply_data && rep.data_size && capacity)
            {
                copy_size = capacity;
                if (copy_size > rep.data_size) copy_size = rep.data_size;
                if (copy_size > rep.u.object_open.runtime_size)
                    copy_size = rep.u.object_open.runtime_size;
                memcpy( info->reply_data, rep.data, copy_size );
            }
            if (info->reply_data && copy_size < capacity &&
                copy_size < rep.u.object_open.runtime_size)
            {
                if (!gfxsrv_d3dkmt_read_runtime_chunks( r->type, rep.u.object_open.global,
                                                        rep.u.object_open.handle,
                                                        info->reply_data, capacity,
                                                        rep.u.object_open.runtime_size,
                                                        &copy_size, status ))
                    return 0;
                if (*status != STATUS_SUCCESS)
                    return 1;
            }
        }
        info->u.reply.reply_header.reply_size = copy_size;
        *status = rep.status;
        return 1;
    }
    case REQ_d3dkmt_share_objects:
    {
        struct d3dkmt_share_objects_request *r = &info->u.req.d3dkmt_share_objects_request;
        struct d3dkmt_share_objects_reply *reply = &info->u.reply.d3dkmt_share_objects_reply;
        const struct object_attributes *attr = NULL;

        req.op = GFXSRV_OP_D3DKMT_SHARE_OBJECTS;
        req.u.share_objects.resource = r->resource;
        req.u.share_objects.mutex = r->mutex;
        req.u.share_objects.sync = r->sync;
        req.u.share_objects.access = r->access;
        if (info->data_count && info->data[0].size >= sizeof(*attr))
        {
            attr = info->data[0].ptr;
            req.u.share_objects.attributes = attr->attributes;
            if (!gfxsrv_set_attr_name( &req, attr, info->data[0].size ))
            {
                *status = STATUS_INVALID_PARAMETER;
                return 1;
            }
        }
        if (!gfxsrv_request_reply( &req, &rep )) return 0;
        if (rep.status == STATUS_SUCCESS)
            reply->handle = rep.u.share_objects.handle;
        *status = rep.status;
        return 1;
    }
    case REQ_d3dkmt_object_open_name:
    {
        struct d3dkmt_object_open_name_request *r = &info->u.req.d3dkmt_object_open_name_request;
        struct d3dkmt_object_open_name_reply *reply = &info->u.reply.d3dkmt_object_open_name_reply;

        req.op = GFXSRV_OP_D3DKMT_OBJECT_OPEN_NAME;
        req.u.object_open_name.type = r->type;
        req.u.object_open_name.access = r->access;
        req.u.object_open_name.attributes = r->attributes;
        req.u.object_open_name.rootdir = r->rootdir;
        if (info->data_count && !gfxsrv_set_request_data( &req, info->data[0].ptr, info->data[0].size ))
        {
            *status = STATUS_INVALID_PARAMETER;
            return 1;
        }
        if (!gfxsrv_request_reply( &req, &rep )) return 0;
        if (rep.status == STATUS_SUCCESS)
            reply->handle = rep.u.object_open_name.handle;
        *status = rep.status;
        return 1;
    }
    case REQ_d3dkmt_mutex_acquire:
    {
        struct d3dkmt_mutex_acquire_request *r = &info->u.req.d3dkmt_mutex_acquire_request;
        struct d3dkmt_mutex_acquire_reply *reply = &info->u.reply.d3dkmt_mutex_acquire_reply;

        req.op = GFXSRV_OP_D3DKMT_MUTEX_ACQUIRE;
        req.u.mutex_acquire.mutex = r->mutex;
        req.u.mutex_acquire.key_value = r->key_value;
        req.u.mutex_acquire.wait_handle = r->wait_handle;
        req.u.mutex_acquire.wait_status = r->wait_status;
        if (!gfxsrv_request_reply( &req, &rep )) return 0;
        if (rep.status == STATUS_SUCCESS)
        {
            reply->fence_value = rep.u.mutex_acquire.fence_value;
            reply->runtime_size = rep.u.mutex_acquire.runtime_size;
            reply->wait_handle = rep.u.mutex_acquire.wait_handle;
            info->u.reply.reply_header.reply_size = 0;
        }
        *status = rep.status;
        return 1;
    }
    case REQ_d3dkmt_mutex_release:
    {
        struct d3dkmt_mutex_release_request *r = &info->u.req.d3dkmt_mutex_release_request;

        req.op = GFXSRV_OP_D3DKMT_MUTEX_RELEASE;
        req.u.mutex_release.mutex = r->mutex;
        req.u.mutex_release.abandon = r->abandon;
        req.u.mutex_release.key_value = r->key_value;
        req.u.mutex_release.fence_value = r->fence_value;
        req.u.mutex_release.runtime_size = r->runtime_size;
        if (info->data_count && !gfxsrv_set_request_data( &req, info->data[0].ptr, info->data[0].size ))
        {
            *status = STATUS_INVALID_PARAMETER;
            return 1;
        }
        if (!gfxsrv_request_reply( &req, &rep )) return 0;
        *status = rep.status;
        return 1;
    }
    default:
        return 0;
    }
}

static int gfxsrv_d3dkmt_handle_to_fd( HANDLE handle, unsigned int access,
                                       int *fd, unsigned int *options,
                                       int *out_status )
{
    gfxsrv_request_t req;
    gfxsrv_reply_t rep;

    if (!out_status) return 0;
    memset( &req, 0, sizeof(req) );
    memset( &rep, 0, sizeof(rep) );
    req.op = GFXSRV_OP_D3DKMT_HANDLE_TO_FD;
    req.u.handle_to_fd.handle = wine_server_obj_handle( handle );
    req.u.handle_to_fd.access = access;
    if (!gfxsrv_request_reply( &req, &rep )) return 0;
    if (rep.status == STATUS_SUCCESS)
    {
        if (fd) *fd = rep.u.handle_to_fd.fd;
        if (options) *options = rep.u.handle_to_fd.options;
    }
    *out_status = (int)rep.status;
    return 1;
}

void myos_d3dkmt_object_release( HANDLE handle )
{
    gfxsrv_request_t req;
    gfxsrv_reply_t rep;

    memset( &req, 0, sizeof(req) );
    memset( &rep, 0, sizeof(rep) );
    req.op = GFXSRV_OP_D3DKMT_OBJECT_RELEASE;
    req.u.object_release.handle = wine_server_obj_handle( handle );
    (void)gfxsrv_request_reply( &req, &rep );
}

int myos_d3dkmt_init( void )
{
    return 1;
}

void myos_d3dkmt_reset( void )
{
    gfxsrv_request_t req;
    gfxsrv_reply_t rep;

    memset( &req, 0, sizeof(req) );
    memset( &rep, 0, sizeof(rep) );
    req.op = GFXSRV_OP_RESET;
    (void)gfxsrv_request_reply( &req, &rep );
}

int myos_d3dkmt_handle_to_fd( HANDLE handle, unsigned int access, int *fd, unsigned int *options )
{
    int gfx_status = 0;

    if (!fd) return STATUS_INVALID_PARAMETER;
    if (gfxsrv_d3dkmt_handle_to_fd( handle, access, fd, options, &gfx_status ))
        return gfx_status;
    return STATUS_INVALID_HANDLE;
}

unsigned int myos_d3dkmt_server_call( struct __server_request_info *info )
{
    unsigned int status;

    if (!info) return STATUS_INVALID_PARAMETER;
    if (gfxsrv_d3dkmt_server_call( info, &status ))
        return status;
    return STATUS_NOT_IMPLEMENTED;
}

static const GUID myos_virgl_uuid =
{
    0x6d796f73, 0x1af4, 0x1050, {0x96, 0x47, 0x76, 0x69, 0x72, 0x67, 0x6c, 0x30}
};

static const struct pci_id myos_virgl_pci_id = {0x1af4, 0x1050, 0, 0};
static const char myos_virgl_name[] = "MyOS VirtIO GPU (virgl)";

static BOOL myos_query_virgl( myos_gpu3d_info_t *info )
{
    if (!info) return FALSE;

    memset( info, 0, sizeof(*info) );
    if (myos_gpu3d_query( info ) != 0) return FALSE;
    if (!(info->flags & MYOS_GPU3D_INFO_DEVICE_PRESENT)) return FALSE;
    if (!(info->flags & MYOS_GPU3D_INFO_VIRGL_ENABLED)) return FALSE;
    if (info->flags & MYOS_GPU3D_INFO_DEVICE_FAILED) return FALSE;
    return TRUE;
}

static char *myos_strdup( const char *src )
{
    size_t len;
    char *ret;

    if (!src) return NULL;
    len = strlen( src ) + 1;
    if (!(ret = malloc( len ))) return NULL;
    memcpy( ret, src, len );
    return ret;
}

struct vulkan_instance *vulkan_instance_create( const struct vulkan_instance_extensions *extensions )
{
    (void)extensions;
    return NULL;
}

BOOL get_vulkan_gpus( struct list *gpus )
{
    struct gpu_info *gpu;
    myos_gpu3d_info_t info;

    if (!gpus) return FALSE;
    if (!myos_query_virgl( &info )) return TRUE;

    if (!(gpu = calloc( 1, sizeof(*gpu) ))) return FALSE;
    gpu->pci_id = myos_virgl_pci_id;
    gpu->name = myos_strdup( myos_virgl_name );
    gpu->uuid = myos_virgl_uuid;
    gpu->memory = MYOS_VIRGL_MEMORY_BYTES;
    if (!gpu->name)
    {
        free( gpu );
        return FALSE;
    }

    list_add_tail( gpus, &gpu->entry );
    return TRUE;
}

BOOL get_opengl_gpus( struct list *gpus )
{
    struct gpu_info *gpu;
    myos_gpu3d_info_t info;

    if (!gpus) return FALSE;
    if (!myos_query_virgl( &info )) return TRUE;

    if (!(gpu = calloc( 1, sizeof(*gpu) ))) return FALSE;
    gpu->pci_id = myos_virgl_pci_id;
    gpu->name = myos_strdup( myos_virgl_name );
    gpu->uuid = myos_virgl_uuid;
    gpu->memory = MYOS_VIRGL_MEMORY_BYTES;
    if (!gpu->name)
    {
        free( gpu );
        return FALSE;
    }

    list_add_tail( gpus, &gpu->entry );
    return TRUE;
}

HANDLE open_shared_resource_from_name( const WCHAR *name )
{
    (void)name;
    return 0;
}

HANDLE open_shared_semaphore_from_name( const WCHAR *name )
{
    (void)name;
    return 0;
}
