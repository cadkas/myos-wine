/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
#include <stdint.h>
#include <string.h>

#include "myos.h"
#include "ntdll_myos_wineserver.h"

#ifndef STATUS_SUCCESS
#define STATUS_SUCCESS ((unsigned int)0x00000000)
#endif
#ifndef STATUS_UNSUCCESSFUL
#define STATUS_UNSUCCESSFUL ((unsigned int)0xC0000001)
#endif
#ifndef STATUS_NOT_IMPLEMENTED
#define STATUS_NOT_IMPLEMENTED ((unsigned int)0xC0000002)
#endif
#ifndef STATUS_INVALID_PARAMETER
#define STATUS_INVALID_PARAMETER ((unsigned int)0xC000000D)
#endif
#ifndef STATUS_INVALID_HANDLE
#define STATUS_INVALID_HANDLE ((unsigned int)0xC0000008)
#endif
#ifndef STATUS_PENDING
#define STATUS_PENDING ((unsigned int)0x00000103)
#endif
#ifndef STATUS_TIMEOUT
#define STATUS_TIMEOUT ((unsigned int)0x00000102)
#endif
#ifndef STATUS_PIPE_DISCONNECTED
#define STATUS_PIPE_DISCONNECTED ((unsigned int)0xC00000B0)
#endif
#ifndef STATUS_PROTOCOL_ERROR
#define STATUS_PROTOCOL_ERROR ((unsigned int)0xC00000CF)
#endif
#ifndef MYOS_WINE_SERVER_BACKEND_WINESERVER
#define MYOS_WINE_SERVER_BACKEND_WINESERVER 0
#endif

#define MYOS_WINESERVER_CONNECT_MSG       1
#define MYOS_WINESERVER_MSGQ_NAME_MAX     32
#define MYOS_WINESERVER_NPIPE_NAME_MAX    64
#define MYOS_WINESERVER_RIGHTS_MAGIC      0x77667264U
#define MYOS_WINESERVER_RIGHTS_KIND_FD    1U
#define MYOS_WINESERVER_RIGHTS_KIND_PIPE  3U
#define MYOS_WINESERVER_RIGHTS_KIND_SOCKET 4U
#define MYOS_WINESERVER_REQUEST_BYTES     64
#define MYOS_WINESERVER_MAX_DATA          5
#define MYOS_WINESERVER_PROTOCOL_VERSION  931U
#define MYOS_WINESERVER_REQ_INIT_FIRST_THREAD 5
#define MYOS_WINESERVER_REQ_TERMINATE_PROCESS 7
#define MYOS_WINESERVER_REQ_SELECT 29
#define MYOS_WINESERVER_REQ_CLOSE_HANDLE 21
#define MYOS_WINESERVER_REQ_ALLOC_FILE_HANDLE 46
#define MYOS_WINESERVER_REQ_GET_HANDLE_FD 48
#define MYOS_WINESERVER_REQ_OPEN_MAPPING 64
#define MYOS_WINESERVER_REQ_GET_MAPPING_INFO 65
#define MYOS_WINESERVER_SELECT_ALERTABLE 1
#define MYOS_WINESERVER_SELECT_WAIT 1
#define MYOS_WINESERVER_SELECT_WAIT_ALL 2
#define MYOS_WINESERVER_APC_RESULT_BYTES 40
#define MYOS_WINESERVER_SELECT_MAX_HANDLES 64
#define MYOS_WINESERVER_TIMEOUT_INFINITE ((int64_t)0x7fffffffffffffffLL)

struct myos_wineserver_connect_req
{
    char reply_queue[MYOS_WINESERVER_MSGQ_NAME_MAX];
    uint32_t client_pid;
    uint32_t sequence;
};

struct myos_wineserver_connect_reply
{
    int32_t status;
    char pipe_name[MYOS_WINESERVER_NPIPE_NAME_MAX];
    uint32_t server_pid;
};

struct myos_wineserver_rights_header
{
    uint32_t magic;
    int32_t fd;
    uint32_t data_size;
    uint32_t kind;
    uint32_t aux_size;
};

struct myos_wineserver_send_fd
{
    uint32_t tid;
    int32_t fd;
};

struct myos_wineserver_request_header
{
    int32_t req;
    uint32_t request_size;
    uint32_t reply_size;
};

struct myos_wineserver_reply_header
{
    unsigned int error;
    uint32_t reply_size;
};

struct myos_wineserver_select_request
{
    struct myos_wineserver_request_header header;
    int32_t flags;
    uint64_t cookie;
    int64_t timeout;
    uint32_t size;
    uint32_t prev_apc;
};

struct myos_wineserver_select_reply
{
    struct myos_wineserver_reply_header header;
    uint32_t apc_handle;
    int32_t signaled;
};

struct myos_wineserver_wake_up_reply
{
    uint64_t cookie;
    int32_t signaled;
    int32_t pad;
};

struct myos_wineserver_init_first_thread_request
{
    struct myos_wineserver_request_header header;
    int32_t unix_pid;
    int32_t unix_tid;
    int32_t debug_level;
    int32_t reply_fd;
    int32_t wait_fd;
};

struct myos_wineserver_init_first_thread_reply
{
    struct myos_wineserver_reply_header header;
    uint32_t pid;
    uint32_t tid;
    int64_t server_start;
    uint32_t session_id;
    uint32_t inproc_device;
    uint32_t info_size;
};

struct myos_wineserver_terminate_process_request
{
    struct myos_wineserver_request_header header;
    uint32_t handle;
    int32_t exit_code;
    uint32_t pad;
};

struct myos_wineserver_close_handle_request
{
    struct myos_wineserver_request_header header;
    uint32_t handle;
};

struct myos_wineserver_alloc_file_handle_request
{
    struct myos_wineserver_request_header header;
    uint32_t access;
    uint32_t attributes;
    int32_t fd;
};

struct myos_wineserver_alloc_file_handle_reply
{
    struct myos_wineserver_reply_header header;
    uint32_t handle;
    uint32_t pad;
};

struct myos_wineserver_get_handle_fd_request
{
    struct myos_wineserver_request_header header;
    uint32_t handle;
};

struct myos_wineserver_get_handle_fd_reply
{
    struct myos_wineserver_reply_header header;
    int32_t type;
    int32_t cacheable;
    uint32_t access;
    uint32_t options;
};

struct myos_wineserver_open_mapping_request
{
    struct myos_wineserver_request_header header;
    uint32_t access;
    uint32_t attributes;
    uint32_t rootdir;
};

struct myos_wineserver_open_mapping_reply
{
    struct myos_wineserver_reply_header header;
    uint32_t handle;
    uint32_t pad;
};

struct myos_wineserver_get_mapping_info_request
{
    struct myos_wineserver_request_header header;
    uint32_t handle;
    uint32_t access;
    uint32_t pad;
};

struct myos_wineserver_get_mapping_info_reply
{
    struct myos_wineserver_reply_header header;
    uint64_t size;
    uint32_t flags;
    uint32_t shared_file;
    uint32_t name_len;
    uint32_t ver_len;
    uint32_t total;
    uint32_t pad;
};

struct myos_wineserver_iovec
{
    const void *ptr;
    uint32_t size;
};

struct myos_wineserver_request_info
{
    unsigned char u[MYOS_WINESERVER_REQUEST_BYTES];
    unsigned int data_count;
    void *reply_data;
    struct myos_wineserver_iovec data[MYOS_WINESERVER_MAX_DATA];
};

static int msg_endpoint = -1;
static int msg_handle = -1;
static int request_fd = -1;
static int reply_read_fd = -1;
static int reply_write_fd = -1;
static int wait_read_fd = -1;
static int wait_write_fd = -1;
static uint32_t server_task_pid;
static uint32_t server_pid;
static uint32_t server_tid;
static uint32_t transport_sequence;

static uint32_t next_sequence(void)
{
    transport_sequence++;
    if (!transport_sequence) transport_sequence = 1;
    return transport_sequence;
}

static int backend_name_is(const char *value, const char *name)
{
    while (*value && *name)
    {
        char a = *value;
        char b = *name;

        if (a >= 'A' && a <= 'Z') a = a - 'A' + 'a';
        if (b >= 'A' && b <= 'Z') b = b - 'A' + 'a';
        if (a != b) return 0;
        value++;
        name++;
    }
    return !*value && !*name;
}

int __cdecl myos_wineserver_transport_backend_enabled(void)
{
    /* cached: this selector runs on every request and getenv is a syscall (222k calls per Firefox load) */
    static const char *override_cached;
    static int override_known;
    if (!override_known) { override_cached = myos_getenv("MYOS_WINE_SERVER_BACKEND"); override_known = 1; }
    const char *override = override_cached;

    if (override && override[0])
    {
        if (backend_name_is(override, "wineserver")) return 1;
        if (backend_name_is(override, "shim")) return 0;
    }

#if MYOS_WINE_SERVER_BACKEND_WINESERVER
    return 1;
#else
    return 0;
#endif
}

static int64_t wineserver_select_timeout_from_ms(int timeout_ms)
{
    uint64_t now_100ns;

    if (timeout_ms < 0) return MYOS_WINESERVER_TIMEOUT_INFINITE;
    if (timeout_ms == 0) return 0;

    now_100ns = myos_timer_get_monotonic_us() * 10ULL;
    return -(int64_t)(now_100ns + (uint64_t)timeout_ms * 10000ULL);
}

static uint32_t hash_name(const char *name)
{
    uint32_t hash = 2166136261U;
    while (*name)
    {
        hash ^= (unsigned char)*name++;
        hash *= 16777619U;
    }
    return hash;
}

static void append_hex32(char *dst, unsigned int size, unsigned int *pos, uint32_t value)
{
    static const char hex[] = "0123456789abcdef";
    int shift;
    for (shift = 28; shift >= 0 && *pos + 1 < size; shift -= 4)
        dst[(*pos)++] = hex[(value >> shift) & 0xf];
    if (*pos < size) dst[*pos] = 0;
}

static void make_server_queue_name(char *name, unsigned int size)
{
    unsigned int pos = 3;
    name[0] = 'w';
    name[1] = 's';
    name[2] = 'u';
    append_hex32(name, size, &pos, hash_name("socket"));
}

static void make_reply_queue_name(char *name, unsigned int size, uint32_t sequence)
{
    unsigned int pos = 3;
    name[0] = 'w';
    name[1] = 's';
    name[2] = 'c';
    append_hex32(name, size, &pos, myos_get_pid());
    append_hex32(name, size, &pos, sequence);
}

static int npipe_send_all(const void *data, uint32_t size)
{
    const unsigned char *ptr = (const unsigned char *)data;
    while (size)
    {
        int ret = myos_npipe_write(msg_endpoint, ptr, (int)size);
        if (ret <= 0) return -1;
        ptr += ret;
        size -= (uint32_t)ret;
    }
    return 0;
}

static int npipe_recv_full(void *data, uint32_t size)
{
    unsigned char *ptr = (unsigned char *)data;
    while (size)
    {
        int ret = myos_npipe_read(msg_endpoint, ptr, (int)size);
        if (ret <= 0) return -1;
        ptr += ret;
        size -= (uint32_t)ret;
    }
    return 0;
}

static int pipe_send_all(int fd, const void *data, uint32_t size)
{
    const unsigned char *ptr = (const unsigned char *)data;
    while (size)
    {
        int ret = myos_pipe_write(fd, ptr, size);
        if (ret <= 0) return -1;
        ptr += ret;
        size -= (uint32_t)ret;
    }
    return 0;
}

static int pipe_recv_full(int fd, void *data, uint32_t size)
{
    unsigned char *ptr = (unsigned char *)data;
    while (size)
    {
        int ret = myos_pipe_read(fd, ptr, size);
        if (ret <= 0) return -1;
        ptr += ret;
        size -= (uint32_t)ret;
    }
    return 0;
}

static int recv_fd_message(void *data, uint32_t data_size, int *out_fd)
{
    struct myos_wineserver_rights_header header;
    if (npipe_recv_full(&header, sizeof(header)) < 0) return -1;
    if (header.magic != MYOS_WINESERVER_RIGHTS_MAGIC) return -1;
    if (header.data_size != data_size) return -1;
    if (header.kind != MYOS_WINESERVER_RIGHTS_KIND_FD &&
        header.kind != MYOS_WINESERVER_RIGHTS_KIND_PIPE &&
        header.kind != MYOS_WINESERVER_RIGHTS_KIND_SOCKET) return -1;
    if (header.aux_size) return -1;
    if (npipe_recv_full(data, data_size) < 0) return -1;
    if (out_fd) *out_fd = header.fd;
    return 0;
}

static int send_fd_message(uint32_t tid, int fd)
{
    struct myos_wineserver_rights_header header;
    struct myos_wineserver_send_fd data;
    int target_fd = fd;
    uint32_t kind = MYOS_WINESERVER_RIGHTS_KIND_FD;

    header.magic = MYOS_WINESERVER_RIGHTS_MAGIC;
    header.data_size = sizeof(data);
    header.aux_size = 0;
    data.tid = tid;
    data.fd = fd;

    if (server_task_pid)
    {
        int dup_fd = myos_file_dup_to_process(fd, server_task_pid);
        if (dup_fd >= 0)
        {
            target_fd = dup_fd;
            kind = MYOS_WINESERVER_RIGHTS_KIND_FD;
        }
        else if ((dup_fd = myos_net_transfer_to_pid(fd, server_task_pid)) >= 0)
        {
            target_fd = dup_fd;
            kind = MYOS_WINESERVER_RIGHTS_KIND_SOCKET;
        }
        else if (myos_pipe_transfer_to_pid(fd, server_task_pid) == 0)
        {
            target_fd = fd;
            kind = MYOS_WINESERVER_RIGHTS_KIND_PIPE;
        }
        else
        {
            return -1;
        }
    }

    header.fd = target_fd;
    header.kind = kind;

    if (npipe_send_all(&header, sizeof(header)) < 0) return -1;
    return npipe_send_all(&data, sizeof(data));
}

static int open_server_queue(const char *name)
{
    int qid;
    int attempt;

    for (attempt = 0; attempt < 250; attempt++)
    {
        qid = myos_msgq_open(name);
        if (qid >= 0) return qid;
        if (attempt == 0)
        {
            myos_set_wine_mode(0);
            myos_start_task("C:\\WINESERVER.EXE", "C:\\WINESERVER.EXE -f");
            myos_set_wine_mode(1);
        }
        myos_sleep(2);
    }
    return -1;
}

static int connect_msg_transport(void)
{
    struct myos_wineserver_connect_req req;
    struct myos_wineserver_connect_reply reply;
    char server_queue[MYOS_WINESERVER_MSGQ_NAME_MAX];
    uint32_t out_type = 0;
    uint32_t out_sender = 0;
    uint32_t sequence = next_sequence();
    int server_qid;
    int reply_qid;
    int n;

    make_server_queue_name(server_queue, sizeof(server_queue));
    server_qid = open_server_queue(server_queue);
    if (server_qid < 0) return -1;

    memset(&req, 0, sizeof(req));
    req.client_pid = myos_get_pid();
    req.sequence = sequence;
    make_reply_queue_name(req.reply_queue, sizeof(req.reply_queue), sequence);

    reply_qid = myos_msgq_create(req.reply_queue);
    if (reply_qid < 0)
    {
        myos_msgq_close(server_qid);
        return -1;
    }

    if (myos_msgq_send(server_qid, MYOS_WINESERVER_CONNECT_MSG, &req, sizeof(req)) != 0)
    {
        myos_msgq_close(reply_qid);
        myos_msgq_close(server_qid);
        return -1;
    }
    myos_msgq_close(server_qid);

    memset(&reply, 0, sizeof(reply));
    n = myos_msgq_recv(reply_qid, MYOS_WINESERVER_CONNECT_MSG,
                       &reply, sizeof(reply), &out_type, &out_sender);
    myos_msgq_close(reply_qid);
    if (n != (int)sizeof(reply) || reply.status) return -1;

    msg_endpoint = myos_npipe_connect(reply.pipe_name);
    if (msg_endpoint < 0) return -1;

    msg_handle = myos_handle_wrap(MYOS_HANDLE_TYPE_NPIPE, msg_endpoint);
    if (msg_handle < 0)
    {
        msg_endpoint = -1;
        return -1;
    }
    server_task_pid = reply.server_pid;
    return 0;
}

static int initialize_first_thread(void)
{
    unsigned char request_buf[MYOS_WINESERVER_REQUEST_BYTES];
    unsigned char reply_buf[MYOS_WINESERVER_REQUEST_BYTES];
    struct myos_wineserver_init_first_thread_request *req =
        (struct myos_wineserver_init_first_thread_request *)request_buf;
    struct myos_wineserver_init_first_thread_reply *reply =
        (struct myos_wineserver_init_first_thread_reply *)reply_buf;
    uint32_t protocol = 0;
    int initial_request_fd = -1;

    if (recv_fd_message(&protocol, sizeof(protocol), &initial_request_fd) < 0)
        return -1;
    if (protocol != MYOS_WINESERVER_PROTOCOL_VERSION || initial_request_fd < 0)
        return -1;
    request_fd = initial_request_fd;

    if (myos_pipe_create(&reply_read_fd, &reply_write_fd) != 0)
        return -1;
    if (myos_pipe_create(&wait_read_fd, &wait_write_fd) != 0)
        return -1;

    if (send_fd_message(0, reply_write_fd) < 0 ||
        send_fd_message(0, wait_write_fd) < 0)
        return -1;

    memset(request_buf, 0, sizeof(request_buf));
    req->header.req = MYOS_WINESERVER_REQ_INIT_FIRST_THREAD;
    req->header.request_size = 0;
    req->header.reply_size = 0;
    req->unix_pid = (int32_t)myos_get_pid();
    req->unix_tid = (int32_t)myos_thread_self();
    req->debug_level = 0;
    req->reply_fd = reply_write_fd;
    req->wait_fd = wait_write_fd;

    if (pipe_send_all(request_fd, request_buf, sizeof(request_buf)) < 0)
        return -1;
    if (pipe_recv_full(reply_read_fd, reply_buf, sizeof(reply_buf)) < 0)
        return -1;
    if (reply->header.error != STATUS_SUCCESS) return -1;

    server_pid = reply->pid;
    server_tid = reply->tid;
    return 0;
}

static void terminate_wineserver_process(void)
{
    unsigned char request_buf[MYOS_WINESERVER_REQUEST_BYTES];
    unsigned char reply_buf[MYOS_WINESERVER_REQUEST_BYTES];
    struct myos_wineserver_terminate_process_request *req =
        (struct myos_wineserver_terminate_process_request *)request_buf;

    if (request_fd < 0 || reply_read_fd < 0) return;

    memset(request_buf, 0, sizeof(request_buf));
    req->header.req = MYOS_WINESERVER_REQ_TERMINATE_PROCESS;
    req->header.request_size = 0;
    req->header.reply_size = 0;
    req->handle = 0;
    req->exit_code = 0;

    if (pipe_send_all(request_fd, request_buf, sizeof(request_buf)) < 0)
        return;
    pipe_recv_full(reply_read_fd, reply_buf, sizeof(reply_buf));
}

int __cdecl myos_wineserver_transport_connect(void)
{
    if (request_fd >= 0) return 0;
    if (connect_msg_transport() < 0) return -1;
    if (initialize_first_thread() < 0)
    {
        myos_wineserver_transport_disconnect();
        return -1;
    }
    return 0;
}

void __cdecl myos_wineserver_transport_disconnect(void)
{
    terminate_wineserver_process();

    if (request_fd >= 0) myos_pipe_close(request_fd);
    if (reply_read_fd >= 0) myos_pipe_close(reply_read_fd);
    if (reply_write_fd >= 0) myos_pipe_close(reply_write_fd);
    if (wait_read_fd >= 0) myos_pipe_close(wait_read_fd);
    if (wait_write_fd >= 0) myos_pipe_close(wait_write_fd);
    if (msg_handle >= 0) myos_handle_close(msg_handle);

    msg_endpoint = -1;
    msg_handle = -1;
    request_fd = -1;
    reply_read_fd = -1;
    reply_write_fd = -1;
    wait_read_fd = -1;
    wait_write_fd = -1;
    server_task_pid = 0;
    server_pid = 0;
    server_tid = 0;
}

int __cdecl myos_wineserver_transport_send_fd(unsigned int tid, int fd)
{
    if (fd < 0) return -1;
    if (myos_wineserver_transport_connect() != 0) return -1;
    return send_fd_message(tid, fd);
}

unsigned int __cdecl myos_wineserver_transport_fd_to_handle(int fd, unsigned int access,
                                                            unsigned int attributes,
                                                            void **handle)
{
    struct myos_wineserver_request_info info;
    struct myos_wineserver_alloc_file_handle_request *req;
    struct myos_wineserver_alloc_file_handle_reply *reply;
    unsigned int status;

    if (handle) *handle = 0;
    if (fd < 0 || !handle) return STATUS_INVALID_PARAMETER;
    if (myos_wineserver_transport_connect() != 0) return STATUS_PIPE_DISCONNECTED;
    if (send_fd_message(0, fd) < 0) return STATUS_INVALID_HANDLE;

    memset(&info, 0, sizeof(info));
    req = (struct myos_wineserver_alloc_file_handle_request *)info.u;
    req->header.req = MYOS_WINESERVER_REQ_ALLOC_FILE_HANDLE;
    req->header.request_size = 0;
    req->header.reply_size = 0;
    req->access = access;
    req->attributes = attributes;
    req->fd = fd;

    status = myos_wineserver_transport_call(&info);
    if (status != STATUS_SUCCESS) return status;

    reply = (struct myos_wineserver_alloc_file_handle_reply *)info.u;
    if (reply->header.error != STATUS_SUCCESS) return reply->header.error;
    if (!reply->handle) return STATUS_INVALID_HANDLE;

    *handle = (void *)(uintptr_t)reply->handle;
    return STATUS_SUCCESS;
}

unsigned int __cdecl myos_wineserver_transport_handle_to_fd(void *handle, unsigned int access,
                                                            int *fd, unsigned int *options)
{
    struct myos_wineserver_request_info info;
    struct myos_wineserver_get_handle_fd_request *req;
    struct myos_wineserver_get_handle_fd_reply *reply;
    uint32_t sent_handle = 0;
    uint32_t handle_value;
    int received_fd = -1;
    unsigned int status;

    if (fd) *fd = -1;
    if (options) *options = 0;
    if (!handle || !fd) return STATUS_INVALID_PARAMETER;
    if (myos_wineserver_transport_connect() != 0) return STATUS_PIPE_DISCONNECTED;

    handle_value = (uint32_t)(uintptr_t)handle;

    memset(&info, 0, sizeof(info));
    req = (struct myos_wineserver_get_handle_fd_request *)info.u;
    req->header.req = MYOS_WINESERVER_REQ_GET_HANDLE_FD;
    req->header.request_size = 0;
    req->header.reply_size = 0;
    req->handle = handle_value;

    status = myos_wineserver_transport_call(&info);
    if (status != STATUS_SUCCESS) return status;

    reply = (struct myos_wineserver_get_handle_fd_reply *)info.u;
    if (reply->header.error != STATUS_SUCCESS) return reply->header.error;

    if (recv_fd_message(&sent_handle, sizeof(sent_handle), &received_fd) < 0)
        return STATUS_PIPE_DISCONNECTED;
    if (sent_handle != handle_value || received_fd < 0)
        return STATUS_PROTOCOL_ERROR;

    *fd = received_fd;
    if (options) *options = reply->options;
    (void)access;
    return STATUS_SUCCESS;
}

static unsigned int close_server_handle(uint32_t handle)
{
    struct myos_wineserver_request_info info;
    struct myos_wineserver_close_handle_request *req;

    if (!handle) return STATUS_INVALID_HANDLE;

    memset(&info, 0, sizeof(info));
    req = (struct myos_wineserver_close_handle_request *)info.u;
    req->header.req = MYOS_WINESERVER_REQ_CLOSE_HANDLE;
    req->header.request_size = 0;
    req->header.reply_size = 0;
    req->handle = handle;

    return myos_wineserver_transport_call(&info);
}

static unsigned int get_mapping_size(uint32_t handle, unsigned int access, unsigned long long *size)
{
    struct myos_wineserver_request_info info;
    struct myos_wineserver_get_mapping_info_request *req;
    struct myos_wineserver_get_mapping_info_reply *reply;
    unsigned int status;

    if (size) *size = 0;
    if (!handle || !size) return STATUS_INVALID_PARAMETER;

    memset(&info, 0, sizeof(info));
    req = (struct myos_wineserver_get_mapping_info_request *)info.u;
    req->header.req = MYOS_WINESERVER_REQ_GET_MAPPING_INFO;
    req->header.request_size = 0;
    req->header.reply_size = 0;
    req->handle = handle;
    req->access = access;

    status = myos_wineserver_transport_call(&info);
    if (status != STATUS_SUCCESS) return status;

    reply = (struct myos_wineserver_get_mapping_info_reply *)info.u;
    if (reply->header.error != STATUS_SUCCESS) return reply->header.error;

    *size = reply->size;
    return STATUS_SUCCESS;
}

unsigned int __cdecl myos_wineserver_transport_open_mapping(const unsigned short *name,
                                                            unsigned int name_bytes,
                                                            unsigned int access,
                                                            void **handle,
                                                            int *fd,
                                                            unsigned long long *size)
{
    struct myos_wineserver_request_info info;
    struct myos_wineserver_open_mapping_request *req;
    struct myos_wineserver_open_mapping_reply *reply;
    uint32_t server_handle;
    int local_fd = -1;
    unsigned int send_bytes = name_bytes;
    unsigned int status;

    if (handle) *handle = NULL;
    if (fd) *fd = -1;
    if (size) *size = 0;
    if (!name || !name_bytes || !handle || !fd || !size) return STATUS_INVALID_PARAMETER;
    if (send_bytes >= sizeof(*name) && name[send_bytes / sizeof(*name) - 1] == 0)
        send_bytes -= sizeof(*name);

    memset(&info, 0, sizeof(info));
    req = (struct myos_wineserver_open_mapping_request *)info.u;
    req->header.req = MYOS_WINESERVER_REQ_OPEN_MAPPING;
    req->header.request_size = send_bytes;
    req->header.reply_size = 0;
    req->access = access;
    req->attributes = 0;
    req->rootdir = 0;
    info.data_count = 1;
    info.data[0].ptr = name;
    info.data[0].size = send_bytes;

    status = myos_wineserver_transport_call(&info);
    if (status != STATUS_SUCCESS) return status;

    reply = (struct myos_wineserver_open_mapping_reply *)info.u;
    if (reply->header.error != STATUS_SUCCESS) return reply->header.error;
    if (!reply->handle) return STATUS_INVALID_HANDLE;

    server_handle = reply->handle;
    status = myos_wineserver_transport_handle_to_fd((void *)(uintptr_t)server_handle,
                                                    access, &local_fd, NULL);
    if (status != STATUS_SUCCESS)
    {
        close_server_handle(server_handle);
        return status;
    }

    status = get_mapping_size(server_handle, access, size);
    close_server_handle(server_handle);
    if (status != STATUS_SUCCESS)
    {
        myos_fclose(local_fd);
        return status;
    }

    *handle = (void *)(uintptr_t)server_handle;
    *fd = local_fd;
    if (!*size) *size = 0x10000;
    return STATUS_SUCCESS;
}

unsigned int __cdecl myos_wineserver_transport_call(void *req_ptr)
{
    struct myos_wineserver_request_info *info =
        (struct myos_wineserver_request_info *)req_ptr;
    struct myos_wineserver_request_header *request;
    struct myos_wineserver_reply_header *reply;
    unsigned char reply_buf[MYOS_WINESERVER_REQUEST_BYTES];
    unsigned char discard[128];
    uint32_t max_reply;
    uint32_t reply_size;
    uint32_t copied;
    unsigned int i;

    if (!req_ptr) return STATUS_INVALID_PARAMETER;
    if (myos_wineserver_transport_connect() != 0) return STATUS_PIPE_DISCONNECTED;

    request = (struct myos_wineserver_request_header *)info->u;
    max_reply = request->reply_size;

    if (pipe_send_all(request_fd, info->u, MYOS_WINESERVER_REQUEST_BYTES) < 0)
        return STATUS_PIPE_DISCONNECTED;

    for (i = 0; i < info->data_count && i < MYOS_WINESERVER_MAX_DATA; i++)
    {
        if (info->data[i].size &&
            pipe_send_all(request_fd, info->data[i].ptr, info->data[i].size) < 0)
            return STATUS_PIPE_DISCONNECTED;
    }

    if (pipe_recv_full(reply_read_fd, reply_buf, sizeof(reply_buf)) < 0)
        return STATUS_PIPE_DISCONNECTED;

    reply = (struct myos_wineserver_reply_header *)reply_buf;
    reply_size = reply->reply_size;

    memcpy(info->u, reply_buf, sizeof(reply_buf));

    copied = 0;
    if (reply_size && info->reply_data && max_reply)
    {
        copied = reply_size < max_reply ? reply_size : max_reply;
        if (pipe_recv_full(reply_read_fd, info->reply_data, copied) < 0)
            return STATUS_PIPE_DISCONNECTED;
    }

    while (copied < reply_size)
    {
        uint32_t chunk = reply_size - copied;
        if (chunk > sizeof(discard)) chunk = sizeof(discard);
        if (pipe_recv_full(reply_read_fd, discard, chunk) < 0)
            return STATUS_PIPE_DISCONNECTED;
        copied += chunk;
    }

    return ((struct myos_wineserver_reply_header *)info->u)->error;
}

unsigned int __cdecl myos_wineserver_transport_wait(const unsigned int *handles,
                                                    unsigned int count,
                                                    int wait_all,
                                                    int alertable,
                                                    int timeout_ms,
                                                    int *out_signaled)
{
    struct myos_wineserver_request_info info;
    struct myos_wineserver_select_request *req;
    struct myos_wineserver_select_reply *reply;
    struct myos_wineserver_wake_up_reply wake;
    unsigned char data[MYOS_WINESERVER_APC_RESULT_BYTES + 4 +
                       MYOS_WINESERVER_SELECT_MAX_HANDLES * 4];
    uint32_t op_size;
    uint64_t cookie;
    unsigned int status;

    if (out_signaled) *out_signaled = -1;
    if (!handles || count == 0 || count > MYOS_WINESERVER_SELECT_MAX_HANDLES)
        return STATUS_INVALID_PARAMETER;
    if (!myos_wineserver_transport_backend_enabled())
        return STATUS_NOT_IMPLEMENTED;
    if (myos_wineserver_transport_connect() != 0)
        return STATUS_PIPE_DISCONNECTED;

    memset(&info, 0, sizeof(info));
    memset(data, 0, sizeof(data));

    op_size = 4 + count * 4;
    *(uint32_t *)(data + MYOS_WINESERVER_APC_RESULT_BYTES) =
        wait_all ? MYOS_WINESERVER_SELECT_WAIT_ALL : MYOS_WINESERVER_SELECT_WAIT;
    memcpy(data + MYOS_WINESERVER_APC_RESULT_BYTES + 4, handles, count * 4);

    req = (struct myos_wineserver_select_request *)info.u;
    req->header.req = MYOS_WINESERVER_REQ_SELECT;
    req->header.request_size = MYOS_WINESERVER_APC_RESULT_BYTES + op_size;
    req->header.reply_size = 0;
    req->flags = alertable ? MYOS_WINESERVER_SELECT_ALERTABLE : 0;
    cookie = ((uint64_t)(uintptr_t)&wake) ^ myos_timer_get_monotonic_us();
    if (!cookie) cookie = 1;
    req->cookie = cookie;
    req->timeout = wineserver_select_timeout_from_ms(timeout_ms);
    req->size = op_size;
    req->prev_apc = 0;

    info.data_count = 1;
    info.data[0].ptr = data;
    info.data[0].size = req->header.request_size;

    status = myos_wineserver_transport_call(&info);
    reply = (struct myos_wineserver_select_reply *)info.u;
    if (status != STATUS_PENDING)
    {
        if (status == STATUS_SUCCESS && out_signaled)
            *out_signaled = reply->signaled;
        return status;
    }

    for (;;)
    {
        if (pipe_recv_full(wait_read_fd, &wake, sizeof(wake)) < 0)
            return STATUS_PIPE_DISCONNECTED;
        if (wake.cookie != cookie)
            continue;
        if (out_signaled) *out_signaled = wake.signaled;
        return (wake.signaled >= 0) ? STATUS_SUCCESS : (unsigned int)wake.signaled;
    }
}
