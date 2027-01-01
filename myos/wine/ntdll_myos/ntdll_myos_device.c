/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_device.c - the device manager for Windows kernel drivers (stage 1 of the driver host).
 *
 * Wine runs kernel drivers (.sys) in user mode: services.exe starts winedevice.exe, which loads
 * ntoskrnl.exe and the driver.  ntoskrnl.exe talks to wineserver's device manager (server/device.c):
 * it registers the devices its drivers create and then loops in get_next_device_request, taking
 * one I/O request after the other and handing each to the driver as an IRP.  MyOS has no
 * wineserver, so both halves live here:
 *
 *   driver process   the ten device requests of the Wine server protocol (version 931), reached
 *                    through wine_server_call -> ntdll_device_server_call.  The manager is a
 *                    message queue "ntdev:<pid>" (its kernel handle is what ntoskrnl waits on);
 *                    every device is published as a small shared memory region named after a
 *                    hash of its NT path, holding the path, the driver's pid and the DEVICE_OBJECT.
 *
 *   any process      NtCreateFile of a device path (directly, or through a symbolic link such as
 *                    \??\Name) finds that region and sends an IRP_CALL_CREATE message; the handle
 *                    it gets (range MYOS_NTH_DEVFILE_BASE) routes NtDeviceIoControlFile,
 *                    NtReadFile, NtWriteFile and NtClose to the driver process the same way.
 *
 * Limits of stage 1: requests are synchronous for the caller (an IRP a driver keeps pending is
 * waited for); input and output data up to DEV_DATA_MAX bytes each; no cancel, no volume / flush
 * requests, no access check on the device object, kernel-object handles are remembered by their
 * handle value only.  Test: build/apptest/drivers/testdrv.c + drvtest.c. */
#include "ntdll_myos_helpers.h"
#include "ntdll_myos_handles.h"
#include "ntdll_myos_win32srv.h"
#include <stddef.h>
#include <string.h>

extern int __attribute__((cdecl)) _snprintf(char *str, size_t len, const char *format, ...);
extern NTSTATUS __stdcall NtOpenSymbolicLinkObject(HANDLE *h, ACCESS_MASK access, POBJECT_ATTRIBUTES attr);
extern NTSTATUS __stdcall NtQuerySymbolicLinkObject(HANDLE h, PUNICODE_STRING target, ULONG *len);
extern NTSTATUS __stdcall NtClose(HANDLE h);

#ifndef STATUS_DEVICE_NOT_CONNECTED
#define STATUS_DEVICE_NOT_CONNECTED ((NTSTATUS)0xC000009D)
#endif
#ifndef STATUS_INVALID_BUFFER_SIZE
#define STATUS_INVALID_BUFFER_SIZE ((NTSTATUS)0xC0000206)
#endif
#define HANDLE_TYPE_MSGQ   9
#define MSGQ_PUBLIC        0x1

#define DEV_MAGIC          0x4d594456u      /* "MYDV" */
#define DEV_DATA_MAX       7936u            /* a queue message carries 8192 bytes */
#define DEV_PATH_MAX       260

/* ---- Wine server protocol, version 931 (wine/server_protocol.h; build/sfsbx/wineproto.sh) ---- */
enum { REQ_set_irp_result = 139, REQ_create_device_manager = 250, REQ_create_device, REQ_delete_device,
       REQ_get_next_device_request, REQ_get_kernel_object_ptr, REQ_set_kernel_object_ptr,
       REQ_grab_kernel_object, REQ_release_kernel_object, REQ_get_kernel_object_handle };
enum { IRP_CALL_NONE, IRP_CALL_CREATE, IRP_CALL_CLOSE, IRP_CALL_READ, IRP_CALL_WRITE, IRP_CALL_FLUSH,
       IRP_CALL_IOCTL, IRP_CALL_VOLUME, IRP_CALL_FREE, IRP_CALL_CANCEL };

struct srv_req_header { int req; uint32_t request_size; uint32_t reply_size; };
struct srv_reply_header { uint32_t error; uint32_t reply_size; };
struct srv_iovec { const void *ptr; uint32_t size; };
struct srv_info {
    union { uint32_t w[16]; struct srv_req_header req; struct srv_reply_header reply; } u;
    uint32_t data_count;
    void *reply_data;
    struct srv_iovec data[5];
};
union srv_irp_params {
    uint32_t type;
    struct { uint32_t type, access, sharing, options; uint64_t device; uint32_t file; } create;
    struct { uint32_t type; int pad; uint64_t file; } close;
    struct { uint32_t type, key, out_size; int pad; uint64_t file; uint64_t pos; } read;
    struct { uint32_t type, key; uint64_t file; uint64_t pos; } write;
    struct { uint32_t type, code, out_size; int pad; uint64_t file; } ioctl;
    struct { uint32_t type; int pad; uint64_t obj; } free;
};
struct req_create_device { struct srv_req_header h; uint32_t rootdir; uint64_t user_ptr; uint32_t manager; };
struct req_delete_device { struct srv_req_header h; uint32_t manager; uint64_t device; };
struct req_get_next { struct srv_req_header h; uint32_t manager, prev, status; uint64_t user_ptr; int pending;
                      uint32_t iosb_status, result; };
struct rep_get_next { struct srv_reply_header h; union srv_irp_params params; uint32_t next, client_tid;
                      uint64_t client_thread; uint32_t in_size; };
struct req_set_irp_result { struct srv_req_header h; uint32_t handle, status, size; };
struct req_kobj_ptr { struct srv_req_header h; uint32_t manager, handle; uint32_t pad; uint64_t user_ptr; };
struct rep_kobj_ptr { struct srv_reply_header h; uint64_t user_ptr; };
struct req_kobj_grab { struct srv_req_header h; uint32_t manager; uint64_t user_ptr; uint32_t access; };
struct rep_handle { struct srv_reply_header h; uint32_t handle; };

/* ---- wire format between a program and the driver process ---- */
typedef struct {
    uint32_t magic, op;             /* IRP_CALL_* */
    uint32_t client_pid, client_tid;
    int32_t  reply_q;               /* the client's reply queue (granted to the driver process) */
    uint32_t seq;                   /* message type of the reply */
    uint64_t device;                /* create: DEVICE_OBJECT */
    uint64_t file;                  /* others: FILE_OBJECT */
    uint32_t access, sharing, options;
    uint32_t code, out_size, in_size;
    uint64_t pos;
    uint8_t  data[DEV_DATA_MAX];
} dev_msg_t;
#define DEV_MSG_HEAD offsetof(dev_msg_t, data)

typedef struct {
    uint32_t magic, status, result, out_len;
    uint64_t file;                  /* create: the FILE_OBJECT the driver process made */
    uint8_t  data[DEV_DATA_MAX];
} dev_reply_t;
#define DEV_REPLY_HEAD offsetof(dev_reply_t, data)

typedef struct {                    /* a published device (shared memory) */
    uint32_t magic, pid;
    uint64_t device;
    char     path[DEV_PATH_MAX];    /* upper case NT path, "\DEVICE\NAME" */
} dev_pub_t;

static volatile long dev_lock_word;
static void dev_lock(void)   { while (__sync_lock_test_and_set(&dev_lock_word, 1)) { myos_task_yield(); } }
static void dev_unlock(void) { __sync_lock_release(&dev_lock_word); }

static void dev_log(const char *fmt, unsigned long long a, unsigned long long b, unsigned long long c)
{
    char line[200];
    _snprintf(line, sizeof(line) - 1, fmt, a, b, c);
    line[sizeof(line) - 1] = 0;
    myos_print(line);
}

static uint32_t path_hash(const char *s, uint32_t seed)
{
    uint32_t h = seed;
    while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
    return h;
}
static void pub_name(const char *upper_path, char *out, size_t cap)
{
    _snprintf(out, cap, "ntdn:%08x%08x", path_hash(upper_path, 2166136261u), path_hash(upper_path, 0x9747b28cu));
    out[cap - 1] = 0;
}
/* UTF-16 NT name -> upper case ASCII; 0 when it does not fit or holds other characters */
static int nt_name_upper(const WCHAR *w, unsigned chars, char *out, size_t cap)
{
    unsigned i;
    if (!w || !chars || chars >= cap) return 0;
    for (i = 0; i < chars; i++) {
        WCHAR c = w[i];
        if (!c || c > 126) return 0;
        if (c >= 'a' && c <= 'z') c -= 32;
        if (c == '/') c = '\\';
        out[i] = (char)c;
    }
    out[chars] = 0;
    return 1;
}

/* =====================================================================================
 * driver process
 * ===================================================================================== */
#define IRP_MAX  128
#define DEVS_MAX 64
static struct { uint32_t handle, own; uint64_t ptr; } *kobj;   /* own: a handle of ours that keeps the object alive (kobj_set) */
static int kobj_count, kobj_max;
static struct { int used; uint32_t handle; int reply_q; uint32_t seq, op, file_token, client; } irps[IRP_MAX];
/* The files programs have open here.  Most programs end without closing them - Windows closes every handle of a program
 * that ends, here nobody told the driver: its files, and what it knows about their threads and processes, stayed for
 * good.  kobj had a fixed size, and after 725 programs (a laptop with Intel's display driver, 25 minutes) no new program
 * got an answer from the display driver any more, without a word in the log. */
static struct { uint32_t pid; uint64_t file; } *opens;
static int opens_count, opens_max, opens_look = 0x7fffffff;
static struct { uint64_t device; int shm; dev_pub_t *pub; } devs[DEVS_MAX];
static int mgr_qid = -1;
static uint32_t mgr_handle;
static uint32_t mgr_pid;                /* the id the manager queue is named after (the thread that made it) */
static int cur_irp = -1;                /* the request handed out by the last get_next_device_request */
static uint32_t cur_client;             /* ... and the process that sent it, as the kernel says */
static dev_msg_t *held;                 /* a request that did not fit into the caller's buffer yet */
static uint32_t next_token = 0x7d000000u;

/* The key of a kernel object: its handle value - but the pseudo handles "current thread" and "current
 * process" name another object in every thread / process.  Keyed by their plain value, all threads of a
 * driver process shared one KTHREAD: the first thread that ended freed it under the others (ntoskrnl
 * drops its reference at thread detach), and KeGetCurrentThread() of the next caller found no thread. */
extern int ntdll_handle_is_thread(HANDLE handle);
extern int ntdll_myos_resolve_thread_handle(HANDLE handle, int *tid_out);
extern int ntdll_myos_resolve_process_handle(HANDLE handle, int *pid_out);

/* Threads and processes are keyed by their id, whatever handle names them: ntoskrnl opens the client's
 * thread anew for every request and closes the handle again, and handle numbers are reused - keyed by
 * the number, the next lookup found another kind of object under it (KeGetCurrentThread() = NULL). */
static uint32_t kobj_key(uint32_t handle)
{
    HANDLE h = (HANDLE)(intptr_t)(int32_t)handle;
    int id = 0;
    if (handle == 0xfffffffeu) return 0xC0000000u | ((uint32_t)myos_thread_self() & 0x1fffffffu);
    if (handle == 0xffffffffu) return 0xA0000000u | ((uint32_t)myos_get_pid() & 0x1fffffffu);
    if (!handle || (handle & 0x80000000u)) return handle;
    if (ntdll_handle_is_thread(h)) {
        if (ntdll_myos_resolve_thread_handle(h, &id) && id > 0) return 0xC0000000u | ((uint32_t)id & 0x1fffffffu);
    } else if (myos_handle_get_type((int)handle) == 7 /* HANDLE_TYPE_TASK */) {
        if (ntdll_myos_resolve_process_handle(h, &id) && id > 0) return 0xA0000000u | ((uint32_t)id & 0x1fffffffu);
    }
    return handle;
}

/* NtClose in a driver process: an object that was known by this handle's number is not known by it
 * any more (threads and processes are known by their id and stay) */
void ntdll_device_handle_closed(HANDLE h)
{
    uint32_t v = (uint32_t)(uintptr_t)h;
    int i;
    if (!kobj || !v || ((v & 0x80000000u) && !wsr_srv_from_handle(h))) return;
    dev_lock();
    for (i = 0; i < kobj_count; i++)
        if (kobj[i].handle == v) {
            if (kobj[i].own) kobj[i].handle = 0;         /* the object lives on by its pointer */
            else { kobj[i] = kobj[kobj_count - 1]; kobj_count--; }
            break;
        }
    dev_unlock();
}

/* room for one more entry in a table that grows; called with the lock held */
static int table_room(void **table, int count, int *max, unsigned each)
{
    static int said;
    void *old = *table, *bigger;
    int n = *max ? *max * 2 : 1024;
    if (count < *max) return 1;
    bigger = myos_alloc((size_t)n * each);
    if (!bigger) {
        if (!said) dev_log("[NTDEV] pid %llu: no memory for a table with %llu entries\n", myos_get_pid(), (unsigned)n, 0);
        said = 1;
        return 0;
    }
    if (old) { memcpy(bigger, old, (size_t)count * each); myos_free(old); }
    *table = bigger; *max = n;
    if (n >= 8192) dev_log("[NTDEV] pid %llu: a table has grown to %llu entries of %llu bytes\n", myos_get_pid(), (unsigned)n, each);
    return 1;
}

/* a program has opened a file of ours: the moment to look for those that are gone */
static void opens_add(uint32_t pid, uint64_t file)
{
    if (!pid || !file) return;
    dev_lock();
    if (table_room((void **)&opens, opens_count, &opens_max, sizeof(*opens))) { opens[opens_count].pid = pid; opens[opens_count++].file = file; }
    opens_look = 0;
    dev_unlock();
}
static void opens_drop(uint64_t file)
{
    int i;
    dev_lock();
    for (i = 0; i < opens_count; i++) if (opens[i].file == file) { opens[i] = opens[--opens_count]; break; }
    dev_unlock();
}
/* the next file whose program has ended, 0: there is none */
static uint64_t opens_orphan(void)
{
    uint64_t file = 0;
    if (opens_look >= opens_count) return 0;
    dev_lock();
    while (opens_look < opens_count && !file) {
        if (myos_task_alive(opens[opens_look].pid)) opens_look++;
        else { file = opens[opens_look].file; opens[opens_look] = opens[--opens_count]; }
    }
    dev_unlock();
    return file;
}

static uint64_t kobj_get(uint32_t handle)
{
    int i; uint64_t p = 0;
    handle = kobj_key(handle);
    dev_lock();
    for (i = 0; i < kobj_count; i++) if (kobj[i].handle == handle) { p = kobj[i].ptr; break; }
    dev_unlock();
    return p;
}
/* A driver may close the handle of an event and go on with the object it referenced (IoCreateNotificationEvent
 * + ObReferenceObject + ZwClose: AMD's display driver); on Windows the reference keeps the object alive.  Events,
 * mutexes and semaphores therefore get a second handle that stays until ntoskrnl drops the object. */
static uint32_t kobj_own_handle(uint32_t handle)
{
    extern NTSTATUS __stdcall NtDuplicateObject(HANDLE, HANDLE, HANDLE, HANDLE *, ACCESS_MASK, ULONG, ULONG);
    HANDLE h = (HANDLE)(intptr_t)(int32_t)handle, dup = 0;
    int type;
    if (!wsr_srv_from_handle(h)) {
        if (!handle || (handle & 0x80000000u) || handle >= 0x10000u) return 0;
        type = myos_handle_get_type((int)handle);
        if (type != MYOS_HANDLE_TYPE_EVENT && type != MYOS_HANDLE_TYPE_MUTEX && type != MYOS_HANDLE_TYPE_SEM) return 0;
    }
    if (NtDuplicateObject((HANDLE)-1, h, (HANDLE)-1, &dup, 0, 0, 2 /* same access */)) return 0;
    return (uint32_t)(uintptr_t)dup;
}

static void kobj_set(uint32_t handle, uint64_t ptr)
{
    extern NTSTATUS __stdcall NtClose(HANDLE);
    int i;
    uint32_t own = kobj_own_handle(handle), old = 0;
    handle = kobj_key(handle);
    dev_lock();
    for (i = 0; i < kobj_count; i++) if (kobj[i].handle == handle) break;
    if (i == kobj_count) {
        if (kobj_count == kobj_max) {            /* full: threads and processes that have ended are asked for by nobody (their numbers never come again) */
            int k = 0;
            for (i = 0; i < kobj_count; i++) {
                uint32_t kind = kobj[i].handle & 0xe0000000u;
                if ((kind != 0xC0000000u && kind != 0xA0000000u) || kobj[i].own || myos_task_alive(kobj[i].handle & 0x1fffffffu)) kobj[k++] = kobj[i];
            }
            kobj_count = k;
            if (k * 2 >= kobj_max) table_room((void **)&kobj, kobj_max, &kobj_max, sizeof(*kobj));   /* otherwise it would be cleared out again and again */
        }
        i = kobj_count;
        if (i < kobj_max) kobj_count++;
    } else old = kobj[i].own;
    if (i < kobj_count) { kobj[i].handle = handle; kobj[i].ptr = ptr; kobj[i].own = own; own = 0; }
    dev_unlock();
    if (own) NtClose((HANDLE)(intptr_t)(int32_t)own);
    if (old) NtClose((HANDLE)(intptr_t)(int32_t)old);
}
/* ntoskrnl freed a kernel object: its pointer names nothing any more */
static void kobj_forget(uint64_t ptr)
{
    extern NTSTATUS __stdcall NtClose(HANDLE);
    int i;
    uint32_t own;
    if (!ptr) return;
    do {
        own = 0;
        dev_lock();
        for (i = 0; i < kobj_count; i++)
            if (kobj[i].ptr == ptr) {
                own = kobj[i].own; kobj[i] = kobj[kobj_count - 1]; kobj_count--; i--;
                if (own) break;
            }
        dev_unlock();
        if (own) NtClose((HANDLE)(intptr_t)(int32_t)own);
    } while (own);
}

static uint32_t kobj_handle_of(uint64_t ptr)
{
    int i; uint32_t h = 0;
    dev_lock();
    for (i = 0; i < kobj_count; i++) if (kobj[i].ptr == ptr) { h = kobj[i].own ? kobj[i].own : kobj[i].handle; break; }
    dev_unlock();
    return h;
}

/* Pre-allocated reusable IOCTL buffers (eliminates per-IOCTL myos_alloc/myos_free kernel syscalls + SMP TLB shootdowns) */
#define DEV_SRV_REPLY_SLOTS 2
static struct { volatile int busy; dev_reply_t *buf; } srv_reply_pool[DEV_SRV_REPLY_SLOTS];
#define DEV_SRV_MSG_SLOTS 2
static struct { volatile int busy; dev_msg_t *buf; } srv_msg_pool[DEV_SRV_MSG_SLOTS];
#define DEV_CLI_IO_SLOTS 4
static struct { volatile int busy; dev_msg_t *m; dev_reply_t *r; } cli_io_pool[DEV_CLI_IO_SLOTS];

static dev_reply_t *srv_reply_acquire(int *slot_out)
{
    for (int i = 0; i < DEV_SRV_REPLY_SLOTS; i++) {
        if (!__sync_lock_test_and_set(&srv_reply_pool[i].busy, 1)) {
            if (!srv_reply_pool[i].buf) srv_reply_pool[i].buf = myos_alloc(sizeof(dev_reply_t));
            if (srv_reply_pool[i].buf) { *slot_out = i; return srv_reply_pool[i].buf; }
            __sync_lock_release(&srv_reply_pool[i].busy);
        }
    }
    *slot_out = -1;
    return myos_alloc(sizeof(dev_reply_t));
}
static void srv_reply_release(dev_reply_t *r, int slot)
{
    if (slot >= 0) __sync_lock_release(&srv_reply_pool[slot].busy);
    else if (r) myos_free(r);
}

static dev_msg_t *srv_msg_acquire(void)
{
    for (int i = 0; i < DEV_SRV_MSG_SLOTS; i++) {
        if (!__sync_lock_test_and_set(&srv_msg_pool[i].busy, 1)) {
            if (!srv_msg_pool[i].buf) srv_msg_pool[i].buf = myos_alloc(sizeof(dev_msg_t));
            if (srv_msg_pool[i].buf) return srv_msg_pool[i].buf;
            __sync_lock_release(&srv_msg_pool[i].busy);
        }
    }
    return myos_alloc(sizeof(dev_msg_t));
}
static void srv_msg_release(dev_msg_t *m)
{
    if (!m) return;
    for (int i = 0; i < DEV_SRV_MSG_SLOTS; i++) {
        if (srv_msg_pool[i].buf == m) { __sync_lock_release(&srv_msg_pool[i].busy); return; }
    }
    myos_free(m);
}

static void irp_reply(int idx, uint32_t status, uint32_t result, const void *data, uint32_t size)
{
    int rslot = -1;
    dev_reply_t *r;
    if (idx < 0 || !irps[idx].used) return;
    r = srv_reply_acquire(&rslot);
    if (r) {
        if (size > DEV_DATA_MAX) size = DEV_DATA_MAX;
        r->magic = DEV_MAGIC; r->status = status; r->result = result; r->out_len = size;
        r->file = irps[idx].op == IRP_CALL_CREATE ? kobj_get(irps[idx].file_token) : 0;
        if (r->file && !status) opens_add(irps[idx].client, r->file);
        if (size && data) memcpy(r->data, data, size);
        if (irps[idx].reply_q >= 0)
            myos_msgq_send(irps[idx].reply_q, irps[idx].seq, r, (uint32_t)DEV_REPLY_HEAD + size);
        srv_reply_release(r, rslot);
    }
    irps[idx].used = 0;
}
static int irp_by_handle(uint32_t handle)
{
    int i;
    for (i = 0; i < IRP_MAX; i++) if (irps[i].used && irps[i].handle == handle) return i;
    return -1;
}

static uint32_t srv_create_device_manager(struct srv_info *info)
{
    char name[32];
    int h;
    if (mgr_qid < 0) {
        _snprintf(name, sizeof(name), "ntdev:%u", (unsigned)myos_get_pid());
        mgr_pid = (uint32_t)myos_get_pid();
        mgr_qid = myos_msgq_create_ex(name, MSGQ_PUBLIC);
        if (mgr_qid < 0) mgr_qid = myos_msgq_create(name);
        if (mgr_qid < 0) return STATUS_INSUFFICIENT_RESOURCES;
        h = myos_handle_wrap(HANDLE_TYPE_MSGQ, mgr_qid);
        if (h <= 0) return STATUS_INSUFFICIENT_RESOURCES;
        mgr_handle = (uint32_t)h;
        dev_log("[NTDEV] pid %llu: device manager, queue %llu handle 0x%llx\n", myos_get_pid(), (unsigned)mgr_qid, mgr_handle);
    }
    ((struct rep_handle *)info)->handle = mgr_handle;
    return 0;
}

static uint32_t srv_create_device(struct srv_info *info)
{
    struct req_create_device *req = (struct req_create_device *)info;
    char path[DEV_PATH_MAX], name[32];
    int i, shm;
    dev_pub_t *pub;

    if (!info->data_count || !nt_name_upper(info->data[0].ptr, info->data[0].size / 2, path, sizeof(path))) {
        /* a device without a name is reached only through its driver */
        return 0;
    }
    pub_name(path, name, sizeof(name));
    shm = myos_shm_create(name, sizeof(dev_pub_t));
    if (shm < 0) return STATUS_OBJECT_NAME_COLLISION;
    pub = myos_shm_map(shm);
    if (!pub) return STATUS_INSUFFICIENT_RESOURCES;
    /* the id of the manager queue, not of the calling thread: PnP devices are created by threads that
       end later, and a client takes a dead id for a dead driver */
    pub->pid = mgr_pid ? mgr_pid : (uint32_t)myos_get_pid(); pub->device = req->user_ptr;
    strncpy(pub->path, path, sizeof(pub->path) - 1);
    pub->magic = DEV_MAGIC;
    dev_lock();
    for (i = 0; i < DEVS_MAX; i++) if (!devs[i].pub) { devs[i].device = req->user_ptr; devs[i].shm = shm; devs[i].pub = pub; break; }
    dev_unlock();
    dev_log("[NTDEV] pid %llu: device '%s' published\n", myos_get_pid(), (unsigned long long)(uintptr_t)path, 0);
    return 0;
}

static uint32_t srv_delete_device(struct srv_info *info)
{
    struct req_delete_device *req = (struct req_delete_device *)info;
    int i;
    dev_lock();
    for (i = 0; i < DEVS_MAX; i++)
        if (devs[i].pub && devs[i].device == req->device) {
            devs[i].pub->magic = 0; devs[i].pub->pid = 0;
            myos_shm_unmap(devs[i].shm);
            devs[i].pub = 0;
        }
    dev_unlock();
    return 0;
}

/* for the display port (wine/myosdxg/borrow.h): whose request is it */
unsigned int __cdecl __myos_drv_client(void) { return cur_client; }

static uint32_t srv_get_next(struct srv_info *info)
{
    struct req_get_next *req = (struct req_get_next *)info;
    struct rep_get_next *rep = (struct rep_get_next *)info;
    uint32_t max = req->h.reply_size, prev = req->prev, status = req->status, iosb_status = req->iosb_status;
    uint32_t result = req->result, has_irp = req->user_ptr != 0, type = 0, sender = 0;
    const void *out = info->data_count ? info->data[0].ptr : 0;
    uint32_t out_size = info->data_count ? info->data[0].size : 0;
    dev_msg_t *m;
    uint64_t orphan;
    int n, idx;

    /* the result of the request handed out last */
    if (cur_irp >= 0) {
        if (prev) irp_reply(cur_irp, has_irp ? iosb_status : status, result, out, out_size);
        else if (!has_irp || !req->pending) irp_reply(cur_irp, status, 0, 0, 0);
        /* else: the driver keeps the IRP - set_irp_result answers it later */
        cur_irp = -1;
    }

    memset(rep, 0, sizeof(*rep));
    m = held;
    if (!m) {
        m = srv_msg_acquire();
        if (!m) return STATUS_NO_MEMORY;
        orphan = opens_orphan();
        if (orphan) {                              /* its program has ended: the driver is told as if it had closed the file */
            memset(m, 0, DEV_MSG_HEAD);
            m->magic = DEV_MAGIC; m->op = IRP_CALL_CLOSE; m->file = orphan; m->reply_q = -1;
            m->client_pid = (uint32_t)myos_get_pid(); m->client_tid = (uint32_t)myos_thread_self();
        } else {
            n = myos_msgq_try_recv(mgr_qid, 0, m, sizeof(*m), &type, &sender);
            if (n < (int)DEV_MSG_HEAD || m->magic != DEV_MAGIC || m->in_size > DEV_DATA_MAX) {
                srv_msg_release(m);
                return STATUS_PENDING;             /* nothing waiting: the caller waits on the queue handle */
            }
            m->client_pid = sender ? sender : m->client_pid;
        }
    }
    rep->in_size = m->in_size;
    if (m->in_size > max) { held = m; return STATUS_BUFFER_OVERFLOW; }
    held = 0;

    for (idx = 0; idx < IRP_MAX; idx++) if (!irps[idx].used) break;
    if (idx == IRP_MAX) { srv_msg_release(m); return STATUS_PENDING; }
    irps[idx].used = 1; irps[idx].reply_q = m->reply_q; irps[idx].seq = m->seq; irps[idx].op = m->op;
    irps[idx].handle = (next_token += 4); irps[idx].file_token = 0; irps[idx].client = m->client_pid;

    rep->params.type = m->op;
    switch (m->op) {
    case IRP_CALL_CREATE:
        irps[idx].file_token = (next_token += 4);
        rep->params.create.access = m->access; rep->params.create.sharing = m->sharing;
        rep->params.create.options = m->options; rep->params.create.device = m->device;
        rep->params.create.file = irps[idx].file_token;
        break;
    case IRP_CALL_CLOSE: rep->params.close.file = m->file; opens_drop(m->file); break;
    case IRP_CALL_READ:  rep->params.read.out_size = m->out_size; rep->params.read.file = m->file; rep->params.read.pos = m->pos; break;
    case IRP_CALL_WRITE: rep->params.write.file = m->file; rep->params.write.pos = m->pos; break;
    case IRP_CALL_IOCTL: rep->params.ioctl.code = m->code; rep->params.ioctl.out_size = m->out_size; rep->params.ioctl.file = m->file; break;
    default:
        irp_reply(idx, STATUS_NOT_SUPPORTED, 0, 0, 0);
        srv_msg_release(m);
        return STATUS_PENDING;
    }
    rep->next = irps[idx].handle;
    rep->client_tid = m->client_tid;
    cur_client = m->client_pid;
    if (m->in_size && info->reply_data) memcpy(info->reply_data, m->data, m->in_size);
    rep->h.reply_size = m->in_size;
    cur_irp = idx;
    srv_msg_release(m);
    return 0;
}

static uint32_t srv_set_irp_result(struct srv_info *info)
{
    struct req_set_irp_result *req = (struct req_set_irp_result *)info;
    int idx = irp_by_handle(req->handle);
    if (idx < 0) return STATUS_INVALID_HANDLE;
    irp_reply(idx, req->status, req->size, info->data_count ? info->data[0].ptr : 0,
              info->data_count ? info->data[0].size : 0);
    return 0;
}

/* wine_server_call of a process without wineserver: the device requests are answered here.
 * Returns STATUS_NOT_IMPLEMENTED for every other request. */
NTSTATUS ntdll_device_server_call(void *req_ptr)
{
    struct srv_info *info = req_ptr;
    uint32_t st;
    if (!info) return STATUS_INVALID_PARAMETER;
    switch (info->u.req.req) {
    case REQ_create_device_manager: st = srv_create_device_manager(info); break;
    case REQ_create_device:         st = srv_create_device(info); break;
    case REQ_delete_device:         st = srv_delete_device(info); break;
    case REQ_get_next_device_request: st = srv_get_next(info); break;
    case REQ_set_irp_result:        st = srv_set_irp_result(info); break;
    case REQ_get_kernel_object_ptr: {
        struct req_kobj_ptr *req = (struct req_kobj_ptr *)info;
        uint64_t p = kobj_get(req->handle);
        ((struct rep_kobj_ptr *)info)->user_ptr = p;
        st = 0;
        break; }
    case REQ_set_kernel_object_ptr: {
        struct req_kobj_ptr *req = (struct req_kobj_ptr *)info;
        kobj_set(req->handle, req->user_ptr);
        st = 0;
        break; }
    case REQ_grab_kernel_object: st = 0; break;
    case REQ_release_kernel_object:
        kobj_forget(((struct req_kobj_grab *)info)->user_ptr);
        st = 0;
        break;
    case REQ_get_kernel_object_handle: {
        struct req_kobj_grab *req = (struct req_kobj_grab *)info;
        uint32_t h = kobj_handle_of(req->user_ptr);
        /* ObOpenObjectByPointer hands the caller a handle of its own, which the caller closes (Wine's
         * KeSetEvent, a driver's ZwClose): the number the object is known by must stay open - a copy.
         * Thread / process keys (bit 31) and device-object handles are no handles to copy. */
        if (h && (!(h & 0x80000000u) || wsr_srv_from_handle((HANDLE)(intptr_t)(int32_t)h))) {
            extern NTSTATUS __stdcall NtDuplicateObject(HANDLE, HANDLE, HANDLE, HANDLE *, ACCESS_MASK, ULONG, ULONG);
            HANDLE dup = 0;
            if (!NtDuplicateObject((HANDLE)-1, (HANDLE)(intptr_t)(int32_t)h, (HANDLE)-1, &dup, 0, 0, 2 /* same access */)
                && dup)
                h = (uint32_t)(uintptr_t)dup;
        }
        if (!h) {       /* a device object of this process: a handle that answers for its name */
            int i;
            dev_lock();
            for (i = 0; i < DEVS_MAX && i < (int)MYOS_NTH_DEVOBJ_SLOTS; i++)
                if (devs[i].pub && devs[i].device == req->user_ptr) { h = (uint32_t)(uintptr_t)myos_nth_make(MYOS_NTH_DEVOBJ_BASE, (uint32_t)i); break; }
            dev_unlock();
        }
        ((struct rep_handle *)info)->handle = h;
        st = h ? 0 : STATUS_INVALID_HANDLE;
        break; }
    default: return STATUS_NOT_IMPLEMENTED;
    }
    info->u.reply.error = st;
    return (NTSTATUS)st;
}

/* =====================================================================================
 * any process: files on devices
 * ===================================================================================== */
#define DEVFILE_MAX MYOS_NTH_DEVFILE_SLOTS
static struct { int used; uint32_t pid; int q; uint64_t file; } devfiles[DEVFILE_MAX];
static int reply_q = -1, reply_h;
static volatile long reply_seq = 0x100;
static uint32_t granted[8];

/* a handle to one of this process's own device objects (ObOpenObjectByPointer in a driver): it has a name
 * (NtQueryObject) and can be closed, nothing else.  Returns the name's length in characters, -1 = no such handle. */
int ntdll_devobj_name(HANDLE h, WCHAR *buf, unsigned cap)
{
    int i = myos_nth_index(h, MYOS_NTH_DEVOBJ_BASE, MYOS_NTH_DEVOBJ_SLOTS), n = -1;
    unsigned k;
    if (i < 0 || i >= DEVS_MAX) return -1;
    dev_lock();
    if (devs[i].pub) {
        for (k = 0; devs[i].pub->path[k] && k + 1 < cap; k++) if (buf) buf[k] = (WCHAR)(unsigned char)devs[i].pub->path[k];
        if (buf && cap) buf[k] = 0;
        n = (int)k;
    }
    dev_unlock();
    return n;
}

int ntdll_device_is_handle(HANDLE h)
{
    int i = myos_nth_index(h, MYOS_NTH_DEVFILE_BASE, MYOS_NTH_DEVFILE_SLOTS);
    return i >= 0 && devfiles[i].used;
}

static int client_setup(uint32_t driver_pid)
{
    char name[32];
    int i;
    dev_lock();
    if (reply_q < 0) {
        _snprintf(name, sizeof(name), "ntdr:%u", (unsigned)myos_get_pid());
        reply_q = myos_msgq_create(name);
        if (reply_q >= 0) reply_h = myos_handle_wrap(HANDLE_TYPE_MSGQ, reply_q);
    }
    if (reply_q >= 0) {
        for (i = 0; i < 8; i++) if (granted[i] == driver_pid) break;
        if (i == 8) {
            myos_msgq_grant(reply_q, driver_pid);
            for (i = 7; i > 0; i--) granted[i] = granted[i - 1];
            granted[0] = driver_pid;
        }
    }
    dev_unlock();
    return reply_q >= 0;
}

/* one request to a driver process and its answer */
static NTSTATUS dev_call(uint32_t pid, int q, dev_msg_t *m, dev_reply_t *r)
{
    uint32_t type = 0, sender = 0, seq;
    int n, waited = 0;

    if (!client_setup(pid)) return STATUS_INSUFFICIENT_RESOURCES;
    seq = (uint32_t)__sync_add_and_fetch(&reply_seq, 1);
    m->magic = DEV_MAGIC; m->client_pid = myos_get_pid(); m->client_tid = (uint32_t)myos_thread_self();
    m->reply_q = reply_q; m->seq = seq;
    n = myos_msgq_send(q, 1, m, (uint32_t)DEV_MSG_HEAD + m->in_size);
    if (n < 0) {
        dev_log("[NTDEV] pid %llu: the request could not be sent to driver process %llu (queue %llu)", myos_get_pid(), pid, (unsigned)q);
        return STATUS_DEVICE_NOT_CONNECTED;
    }
    for (;;) {
        n = myos_msgq_try_recv(reply_q, seq, r, sizeof(*r), &type, &sender);
        if (n >= (int)DEV_REPLY_HEAD && r->magic == DEV_MAGIC) return STATUS_SUCCESS;
        if (reply_h > 0) myos_wait_single(reply_h, 50);
        else myos_task_sleep(1);
        if (++waited % 20 == 0 && !myos_task_alive(pid)) {       /* the driver process is gone */
            dev_log("[NTDEV] pid %llu: no answer and driver process %llu is gone (waited %llu rounds)\n", myos_get_pid(), pid, (unsigned)waited);
            return STATUS_DEVICE_NOT_CONNECTED;
        }
    }
}

/* the published device behind an NT path; follows \??\, \DosDevices\ and \GLOBAL??\ links */
static int pub_lookup(const char *upper_path, dev_pub_t *out)
{
    char pname[32];
    int shm, ok = 0;
    dev_pub_t *pub;
    pub_name(upper_path, pname, sizeof(pname));
    shm = myos_shm_open(pname);
    if (shm < 0) return 0;
    pub = myos_shm_map(shm);
    if (pub && pub->magic == DEV_MAGIC && pub->pid && !strcmp(pub->path, upper_path)) { *out = *pub; ok = 1; }
    myos_shm_unmap(shm);
    return ok && myos_task_alive(out->pid);
}

/* the target of a symbolic link another process published (ntdll_myos_stubs.c: a named kernel
 * mapping "objlink:<path>" holding the target text) */
static int link_target(const char *link_path, char *target, int cap)
{
    char kn[160], canon[128];
    int id, i;
    uint64_t va;
    if (!myos_objlink_canon(link_path, canon, sizeof(canon)) || strlen(canon) + 8 >= 128) return 0;
    _snprintf(kn, sizeof(kn), "objlink:%s", canon);
    id = myos_open_file_mapping(kn);
    if (id < 0) return 0;
    va = myos_map_view_of_file(id, 0, 0x1000);
    if (va) {
        const char *t = (const char *)(uintptr_t)va;
        for (i = 0; i < cap - 1 && t[i]; i++) target[i] = t[i];
        target[i] = 0;
        myos_unmap_view_of_file(va);
    }
    myos_close_file_mapping(id);
    return va != 0 && target[0];
}

static void upper_ascii(char *s)
{
    for (; *s; s++) if (*s >= 'a' && *s <= 'z') *s -= 32;
}

static int find_device(const WCHAR *name, unsigned chars, dev_pub_t *out)
{
    /* \??\X, \DosDevices\X and \GLOBAL??\X are one directory on Windows; a link was created under
     * one of the three spellings - all are tried */
    static const char *const pres[3] = { "\\??\\", "\\DosDevices\\", "\\GLOBAL??\\" };
    char path[DEV_PATH_MAX], upper[DEV_PATH_MAX], link[DEV_PATH_MAX + 16], target[DEV_PATH_MAX];
    unsigned i, k;
    const char *rest = 0;

    if (!name || !chars || chars >= sizeof(path)) return 0;
    for (i = 0; i < chars; i++) { if (!name[i] || name[i] > 126) return 0; path[i] = (char)name[i]; }
    path[chars] = 0;
    strcpy(upper, path); upper_ascii(upper);
    if (pub_lookup(upper, out)) return 1;
    for (k = 0; k < 3 && !rest; k++) {
        size_t n = strlen(pres[k]);
        char head[16];
        if (strlen(path) <= n) continue;
        memcpy(head, upper, n); head[n] = 0;
        strcpy(link, pres[k]); upper_ascii(link);
        if (!strcmp(head, link)) rest = path + n;
    }
    if (!rest) return 0;
    for (k = 0; k < 3; k++) {
        _snprintf(link, sizeof(link), "%s%s", pres[k], rest);
        link[sizeof(link) - 1] = 0;
        if (!link_target(link, target, sizeof(target))) continue;
        upper_ascii(target);
        if (pub_lookup(target, out)) return 1;
        dev_log("[NTDEV] link '%s' names '%s', which no driver process publishes\n", (unsigned long long)(uintptr_t)link,
                (unsigned long long)(uintptr_t)target, 0);
    }
    return 0;
}

/* NtCreateFile: 1 = the name is a device of a driver process (*status / *handle are set), 0 = not ours */
int ntdll_device_open(const WCHAR *name, unsigned chars, ACCESS_MASK access, ULONG sharing, ULONG options,
                      HANDLE *handle, NTSTATUS *status)
{
    static const char dev_prefix[] = "\\DEVICE\\";
    dev_pub_t pub;
    dev_msg_t *m;
    dev_reply_t *r;
    char q_name[32], head[12];
    unsigned i;
    int q, slot;

    if (!name || chars < 5 || chars >= DEV_PATH_MAX || name[0] != '\\') return 0;
    /* only names that can be a device or a link to one: \Device\X, \??\X, \DosDevices\X, \GLOBAL??\X
     * with X free of ':' (drive paths, volume names and streams are the file system's) */
    for (i = 0; i < chars; i++) if (name[i] == ':') return 0;
    for (i = 0; i < 8 && i < chars; i++) { WCHAR c = name[i]; head[i] = (char)((c >= 'a' && c <= 'z') ? c - 32 : c); }
    head[i] = 0;
    if (strncmp(head, dev_prefix, 8) && strncmp(head, "\\??\\", 4) && strncmp(head, "\\DOSDEVI", 8) && strncmp(head, "\\GLOBAL?", 8))
        return 0;
    /* named pipes and the devices ntdll serves itself are not a driver's */
    if (chars >= 9 && !strncmp(head, "\\??\\", 4) && (name[4] == 'p' || name[4] == 'P') && (name[5] == 'i' || name[5] == 'I') &&
        (name[6] == 'p' || name[6] == 'P') && (name[7] == 'e' || name[7] == 'E') && name[8] == '\\')
        return 0;
    {   /* every socket, console handle and network question opens one of these */
        static const char *const own[] = { "\\DEVICE\\AFD", "\\DEVICE\\CONDRV", "\\DEVICE\\NAMEDPIPE", "\\DEVICE\\NULL", "\\DEVICE\\NSI",
                                           "\\DEVICE\\MOUNTPOINTMANAGER", "\\??\\NSI", "\\??\\NUL", "\\??\\CONIN$", "\\??\\CONOUT$", "\\??\\MOUNTPOINTMANAGER" };
        for (i = 0; i < sizeof(own) / sizeof(own[0]); i++) {
            unsigned k = 0;
            while (own[i][k] && k < chars && (name[k] >= 'a' && name[k] <= 'z' ? name[k] - 32 : name[k]) == (WCHAR)own[i][k]) k++;
            if (!own[i][k] && (k == chars || name[k] == '\\')) return 0;
        }
    }
    if (!find_device(name, chars, &pub)) return 0;

    _snprintf(q_name, sizeof(q_name), "ntdev:%u", (unsigned)pub.pid);
    q = myos_msgq_open(q_name);
    if (q < 0) { *status = STATUS_DEVICE_NOT_CONNECTED; return 1; }
    m = myos_alloc(sizeof(*m)); r = myos_alloc(sizeof(*r));
    if (!m || !r) { if (m) myos_free(m); if (r) myos_free(r); myos_msgq_close(q); *status = STATUS_NO_MEMORY; return 1; }
    memset(m, 0, DEV_MSG_HEAD);
    m->op = IRP_CALL_CREATE; m->device = pub.device; m->access = access; m->sharing = sharing; m->options = options;
    *status = dev_call(pub.pid, q, m, r);
    if (*status == STATUS_SUCCESS) *status = (NTSTATUS)r->status;
    if (*status == STATUS_SUCCESS) {
        dev_lock();
        for (slot = 1; slot < (int)DEVFILE_MAX; slot++) if (!devfiles[slot].used) break;
        if (slot < (int)DEVFILE_MAX) { devfiles[slot].used = 1; devfiles[slot].pid = pub.pid; devfiles[slot].q = q; devfiles[slot].file = r->file; }
        dev_unlock();
        if (slot < (int)DEVFILE_MAX) *handle = myos_nth_make(MYOS_NTH_DEVFILE_BASE, (uint32_t)slot);
        else *status = STATUS_INSUFFICIENT_RESOURCES;
    }
    if (*status != STATUS_SUCCESS) myos_msgq_close(q);
    myos_free(m); myos_free(r);
    return 1;
}

/* ioctl / read / write on a device file.  op = IRP_CALL_*; *info = bytes returned */
NTSTATUS ntdll_device_io(HANDLE h, int op, ULONG code, const void *in, ULONG in_size, void *out, ULONG out_size,
                         ULONGLONG pos, uintptr_t *info)
{
    int i = myos_nth_index(h, MYOS_NTH_DEVFILE_BASE, MYOS_NTH_DEVFILE_SLOTS);
    int pslot = -1;
    dev_msg_t *m = 0;
    dev_reply_t *r = 0;
    NTSTATUS st;

    if (info) *info = 0;
    if (i < 0 || !devfiles[i].used) return STATUS_INVALID_HANDLE;
    if (in_size > DEV_DATA_MAX || out_size > DEV_DATA_MAX) return STATUS_INVALID_BUFFER_SIZE;
    /* a direct-I/O ioctl carries its output buffer behind the input data (ntoskrnl dispatch_ioctl) */
    if (op == IRP_CALL_IOCTL && (code & 3) != 0 && in_size + out_size > DEV_DATA_MAX) return STATUS_INVALID_BUFFER_SIZE;
    for (int s = 0; s < DEV_CLI_IO_SLOTS; s++) {
        if (!__sync_lock_test_and_set(&cli_io_pool[s].busy, 1)) {
            if (!cli_io_pool[s].m) cli_io_pool[s].m = myos_alloc(sizeof(*m));
            if (!cli_io_pool[s].r) cli_io_pool[s].r = myos_alloc(sizeof(*r));
            if (cli_io_pool[s].m && cli_io_pool[s].r) {
                pslot = s;
                m = cli_io_pool[s].m;
                r = cli_io_pool[s].r;
                break;
            }
            __sync_lock_release(&cli_io_pool[s].busy);
        }
    }
    if (pslot < 0) {
        m = myos_alloc(sizeof(*m)); r = myos_alloc(sizeof(*r));
        if (!m || !r) { if (m) myos_free(m); if (r) myos_free(r); return STATUS_NO_MEMORY; }
    }
    memset(m, 0, DEV_MSG_HEAD);
    m->op = (uint32_t)op; m->file = devfiles[i].file; m->code = code; m->out_size = out_size; m->pos = pos;
    m->in_size = in_size;
    if (in_size && in) memcpy(m->data, in, in_size);
    if (op == IRP_CALL_IOCTL && (code & 3) != 0 && out_size) {
        if (out) memcpy(m->data + in_size, out, out_size); else memset(m->data + in_size, 0, out_size);
        m->in_size = in_size + out_size;
    }
    st = dev_call(devfiles[i].pid, devfiles[i].q, m, r);
    if (st == STATUS_SUCCESS) {
        st = (NTSTATUS)r->status;
        if (r->out_len && out) memcpy(out, r->data, r->out_len < out_size ? r->out_len : out_size);
        if (info) *info = r->result;
    }
    if (pslot >= 0) __sync_lock_release(&cli_io_pool[pslot].busy);
    else { myos_free(m); myos_free(r); }
    return st;
}

NTSTATUS ntdll_device_close(HANDLE h)
{
    int i = myos_nth_index(h, MYOS_NTH_DEVFILE_BASE, MYOS_NTH_DEVFILE_SLOTS);
    dev_msg_t *m;
    dev_reply_t *r;

    if (i < 0 || !devfiles[i].used) return STATUS_INVALID_HANDLE;
    m = myos_alloc(sizeof(*m)); r = myos_alloc(sizeof(*r));
    if (m && r) {
        memset(m, 0, DEV_MSG_HEAD);
        m->op = IRP_CALL_CLOSE; m->file = devfiles[i].file;
        dev_call(devfiles[i].pid, devfiles[i].q, m, r);
    }
    if (m) myos_free(m);
    if (r) myos_free(r);
    myos_msgq_close(devfiles[i].q);
    dev_lock();
    devfiles[i].used = 0;
    dev_unlock();
    return STATUS_SUCCESS;
}

/* Hardware access for the driver host: ntoskrnl.exe / hal.dll (Wine patch 0066, myos_hw.c) reach the
 * kernel's myos_drv_ctl (kernel/drvhost.c) through this export. */
long long __cdecl __myos_drv_ctl(unsigned int op, void *request)
{
    return myos_drv_ctl(op, request);
}

/* PCI / USB / virtio device enumeration for Wine setupapi (seeds Enum\PCI for Windows driver installers). */
int __cdecl __myos_device_enum(unsigned int index, void *info)
{
    return myos_device_enum(index, (myos_device_info_t *)info);
}
