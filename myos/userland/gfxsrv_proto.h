/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
#ifndef GFXSRV_PROTO_H
#define GFXSRV_PROTO_H

#include <stdint.h>

/*
 * gfxsrv owns cross-task graphics compatibility objects that should not live
 * in the Wine server shim.  The initial protocol covers Wine's D3DKMT
 * shared/global/sync object requests; rendering/device IO remains in the
 * kernel/driver interfaces.
 */

#define GFXSRV_SERVER_QNAME   "gfxsrv"
#define GFXSRV_CLIENT_QPREFIX "gfxclt:"

#define GFXSRV_MSG_REQUEST 0x47534601u /* 'GSF\1' */
#define GFXSRV_MSG_REPLY   0x47534602u /* 'GSF\2' */

#define GFXSRV_DATA_SIZE         4096u
#define GFXSRV_RUNTIME_MAX_SIZE  (16u * 1024u * 1024u)

#define GFXSRV_D3DKMT_OBJECT_HANDLE_BASE 0x24000u
#define GFXSRV_D3DKMT_SHARED_HANDLE_BASE 0x64000u   /* NT handles: + ((index + 1) << 2) */
#define GFXSRV_D3DKMT_SHARED_HANDLE_LIMIT 0x68000u

#define GFXSRV_STATUS_SUCCESS               0x00000000u
#define GFXSRV_STATUS_INVALID_HANDLE        0xC0000008u
#define GFXSRV_STATUS_INVALID_PARAMETER     0xC000000Du
#define GFXSRV_STATUS_NO_MEMORY             0xC0000017u
#define GFXSRV_STATUS_OBJECT_NAME_NOT_FOUND 0xC0000034u
#define GFXSRV_STATUS_NOT_IMPLEMENTED       0xC0000002u

enum gfxsrv_op {
    GFXSRV_OP_PING = 1,
    GFXSRV_OP_RESET = 2,
    GFXSRV_OP_PROCESS_EXIT = 3,

    GFXSRV_OP_D3DKMT_OBJECT_CREATE = 10,
    GFXSRV_OP_D3DKMT_OBJECT_UPDATE = 11,
    GFXSRV_OP_D3DKMT_OBJECT_QUERY = 12,
    GFXSRV_OP_D3DKMT_OBJECT_OPEN = 13,
    GFXSRV_OP_D3DKMT_SHARE_OBJECTS = 14,
    GFXSRV_OP_D3DKMT_OBJECT_OPEN_NAME = 15,
    GFXSRV_OP_D3DKMT_MUTEX_ACQUIRE = 16,
    GFXSRV_OP_D3DKMT_MUTEX_RELEASE = 17,
    GFXSRV_OP_D3DKMT_HANDLE_TO_FD = 18,
    GFXSRV_OP_D3DKMT_OBJECT_RELEASE = 19,
    GFXSRV_OP_D3DKMT_RUNTIME_WRITE = 20,
    GFXSRV_OP_D3DKMT_RUNTIME_READ = 21,
};

enum gfxsrv_d3dkmt_type {
    GFXSRV_D3DKMT_ADAPTER    = 1,
    GFXSRV_D3DKMT_DEVICE     = 2,
    GFXSRV_D3DKMT_SOURCE     = 3,
    GFXSRV_D3DKMT_MUTEX      = 4,
    GFXSRV_D3DKMT_SYNC       = 5,
    GFXSRV_D3DKMT_RESOURCE   = 6,
    GFXSRV_D3DKMT_ALLOCATION = 7,
};

typedef struct {
    uint32_t op;
    uint32_t req_id;
    uint32_t client_pid; /* reply queue id; often the Wine thread id */
    uint32_t owner_pid;  /* process that owns created/opened handles */
    uint32_t data_size;
    uint32_t _pad;
    union {
        struct {
            uint32_t pid;
        } process_exit;
        struct {
            uint32_t type;
            int32_t fd;
            uint32_t value;
            uint32_t runtime_size;
        } object_create;
        struct {
            uint32_t type;
            uint32_t global;
            uint32_t runtime_size;
        } object_update;
        struct {
            uint32_t type;
            uint32_t global;
            uint32_t handle;
        } object_query;
        struct {
            uint32_t type;
            uint32_t global;
            uint32_t handle;
        } object_open;
        struct {
            uint32_t resource;
            uint32_t mutex;
            uint32_t sync;
            uint32_t access;
            uint32_t attributes;
        } share_objects;
        struct {
            uint32_t type;
            uint32_t access;
            uint32_t attributes;
            uint32_t rootdir;
        } object_open_name;
        struct {
            uint32_t mutex;
            uint64_t key_value;
            uint32_t wait_handle;
            uint32_t wait_status;
        } mutex_acquire;
        struct {
            uint32_t mutex;
            uint32_t abandon;
            uint64_t key_value;
            uint64_t fence_value;
            uint32_t runtime_size;
        } mutex_release;
        struct {
            uint32_t handle;
            uint32_t access;
        } handle_to_fd;
        struct {
            uint32_t handle;
        } object_release;
        struct {
            uint32_t type;
            uint32_t global;
            uint32_t handle;
            uint32_t offset;
        } runtime_chunk;
    } u;
    uint8_t data[GFXSRV_DATA_SIZE];
} gfxsrv_request_t;

typedef struct {
    uint32_t op;
    uint32_t req_id;
    uint32_t status;
    uint32_t data_size;
    union {
        struct {
            uint32_t global;
            uint32_t handle;
        } object_create;
        struct {
            uint32_t runtime_size;
        } object_query;
        struct {
            uint32_t global;
            uint32_t handle;
            uint32_t runtime_size;
        } object_open;
        struct {
            uint32_t handle;
        } share_objects;
        struct {
            uint32_t handle;
        } object_open_name;
        struct {
            uint64_t fence_value;
            uint32_t runtime_size;
            uint32_t wait_handle;
        } mutex_acquire;
        struct {
            int32_t fd;
            uint32_t options;
        } handle_to_fd;
        struct {
            uint32_t runtime_size;
            uint32_t offset;
        } runtime_chunk;
    } u;
    uint8_t data[GFXSRV_DATA_SIZE];
} gfxsrv_reply_t;

#endif /* GFXSRV_PROTO_H */
