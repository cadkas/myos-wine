/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
#include "ntdll_myos_helpers.h"
#include "ntdll_myos_handles.h"   /* NT handle ranges (A4) */
#include "dll_debug.h"

#ifndef STATUS_OBJECT_NAME_NOT_FOUND
#define STATUS_OBJECT_NAME_NOT_FOUND ((NTSTATUS)0xC0000034L)
#endif
#ifndef STATUS_PORT_MESSAGE_TOO_LONG
#define STATUS_PORT_MESSAGE_TOO_LONG ((NTSTATUS)0xC000002FL)
#endif
#ifndef STATUS_PORT_DISCONNECTED
#define STATUS_PORT_DISCONNECTED ((NTSTATUS)0xC0000037L)
#endif
#ifndef STATUS_PORT_CONNECTION_REFUSED
#define STATUS_PORT_CONNECTION_REFUSED ((NTSTATUS)0xC0000041L)
#endif
#ifndef STATUS_REPLY_MESSAGE_MISMATCH
#define STATUS_REPLY_MESSAGE_MISMATCH ((NTSTATUS)0xC000021FL)
#endif
#ifndef STATUS_INVALID_PARAMETER
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)
#endif
#ifndef STATUS_INVALID_HANDLE
#define STATUS_INVALID_HANDLE ((NTSTATUS)0xC0000008L)
#endif
#ifndef STATUS_NOT_IMPLEMENTED
#define STATUS_NOT_IMPLEMENTED ((NTSTATUS)0xC0000002L)
#endif
#ifndef STATUS_NO_MEMORY
#define STATUS_NO_MEMORY ((NTSTATUS)0xC0000017L)
#endif
#ifndef STATUS_UNSUCCESSFUL
#define STATUS_UNSUCCESSFUL ((NTSTATUS)0xC0000001L)
#endif

typedef short CSHORT_NPF;

typedef struct _SECURITY_QUALITY_OF_SERVICE_NPF
{
    ULONG Length;
    ULONG ImpersonationLevel;
    UCHAR ContextTrackingMode;
    UCHAR EffectiveOnly;
} SECURITY_QUALITY_OF_SERVICE_NPF;

typedef struct _PORT_MESSAGE_NPF
{
    union
    {
        struct
        {
            CSHORT_NPF DataLength;
            CSHORT_NPF TotalLength;
        } s1;
        ULONG Length;
    } u1;
    union
    {
        struct
        {
            CSHORT_NPF Type;
            CSHORT_NPF DataInfoOffset;
        } s2;
        ULONG ZeroInit;
    } u2;
    union
    {
        CLIENT_ID ClientId;
        double DoNotUseThisField;
    };
    ULONG MessageId;
    union
    {
        ULONG_PTR ClientViewSize;
        ULONG CallbackId;
    };
} PORT_MESSAGE_NPF;

#define LPC_REQUEST_NPF            1
#define LPC_REPLY_NPF              2
#define LPC_DATAGRAM_NPF           3
#define LPC_CLIENT_DIED_NPF        6
#define LPC_CONNECTION_REQUEST_NPF 10
#define LPC_CONNECTION_REFUSED_NPF 11

#define MYOS_NT_LPC_HANDLE_BASE MYOS_NTH_LPC_BASE   /* + (slot << 2): ntdll_myos_handles.h */
#define MYOS_LPC_HANDLE_INITIAL_SLOTS 128
#define MYOS_LPC_OBJECT_INITIAL_SLOTS 96
#define MYOS_LPC_QREF_INITIAL_SLOTS 64
#define MYOS_LPC_PENDING_INITIAL_SLOTS 64
#define MYOS_LPC_QUEUE_NAME_MAX 32
#define MYOS_LPC_OBJECT_NAME_MAX 96
#define MYOS_LPC_MAX_MESSAGE_SIZE 4096
#define PORT_MAXIMUM_MESSAGE_LENGTH 512

#define LPC_PACKET_CONNECT_REQ   1u
#define LPC_PACKET_CONNECT_REPLY 2u
#define LPC_PACKET_DATAGRAM      3u
#define LPC_PACKET_REQUEST       4u
#define LPC_PACKET_REPLY         5u

#define TOKEN_TYPE_PRIMARY_NPF            1
#define TOKEN_TYPE_IMPERSONATION_NPF      2
#define TOKEN_IMP_LEVEL_IDENTIFICATION_NPF 1
#define TOKEN_IMP_LEVEL_IMPERSONATION_NPF  2

typedef enum _lpc_object_kind_t
{
    LPC_OBJECT_FREE = 0,
    LPC_OBJECT_CONNECTION_PORT,
    LPC_OBJECT_SERVER_COMM_PORT,
    LPC_OBJECT_CLIENT_COMM_PORT
} lpc_object_kind_t;

typedef struct _lpc_packet_t
{
    ULONG kind;
    ULONG message_size;
    ULONG max_message_length;
    ULONG reserved;
    char queue_name[MYOS_LPC_QUEUE_NAME_MAX];
    unsigned char message[MYOS_LPC_MAX_MESSAGE_SIZE];
} lpc_packet_t;

typedef struct _lpc_qref_t
{
    int used;
    int qid;
    int refs;
    char name[MYOS_LPC_QUEUE_NAME_MAX];
} lpc_qref_t;

typedef struct _lpc_object_t
{
    int used;
    int refcount;
    int inherit;
    lpc_object_kind_t kind;
    int qid;
    int reply_qid;
    ULONG max_conn_info_len;
    ULONG max_message_len;
    ULONG_PTR port_context;
    ULONG pending_reply_msgid;
    int accept_complete_needed;
    char object_name[MYOS_LPC_OBJECT_NAME_MAX];
    char queue_name[MYOS_LPC_QUEUE_NAME_MAX];
    char reply_queue_name[MYOS_LPC_QUEUE_NAME_MAX];
    ULONG connect_reply_size;
    unsigned char connect_reply_message[MYOS_LPC_MAX_MESSAGE_SIZE];
} lpc_object_t;

typedef struct _lpc_handle_t
{
    int used;
    int object_id;
} lpc_handle_t;

typedef struct _lpc_pending_connect_t
{
    int used;
    int connection_object_id;
    ULONG message_id;
    char client_reply_queue[MYOS_LPC_QUEUE_NAME_MAX];
} lpc_pending_connect_t;

static lpc_qref_t *g_lpc_qrefs;
static size_t g_lpc_qref_capacity;
static lpc_object_t *g_lpc_objects;
static size_t g_lpc_object_capacity;
static lpc_handle_t *g_lpc_handles;
static size_t g_lpc_handle_capacity;
static lpc_pending_connect_t *g_lpc_pending;
static size_t g_lpc_pending_capacity;
static volatile int g_lpc_lock = 0;
static volatile ULONG g_lpc_seq = 1;

extern void *memset(void *, int, unsigned long long);
extern void *memcpy(void *, const void *, unsigned long long);

static int lpc_grow_array(void **array, size_t *capacity, size_t needed,
                          size_t initial, size_t elem_size)
{
    size_t new_capacity;
    size_t bytes;
    void *new_array;

    if (!array || !capacity || !elem_size) return 0;
    if (needed < *capacity) return 1;
    new_capacity = *capacity ? *capacity : initial;
    if (!new_capacity) new_capacity = 1;
    while (new_capacity <= needed)
    {
        if (new_capacity > ((size_t)-1) / 2) return 0;
        new_capacity *= 2;
    }
    if (ntdll_myos_size_mul_overflow(new_capacity, elem_size, &bytes)) return 0;
    new_array = ntdll_myos_zalloc(bytes);
    if (!new_array) return 0;
    if (*array && *capacity)
    {
        memcpy(new_array, *array, (*capacity) * elem_size);
        myos_free(*array);
    }
    *array = new_array;
    *capacity = new_capacity;
    return 1;
}

static int lpc_ensure_qref_capacity(size_t index)
{
    return lpc_grow_array((void **)&g_lpc_qrefs, &g_lpc_qref_capacity, index,
                          MYOS_LPC_QREF_INITIAL_SLOTS, sizeof(*g_lpc_qrefs));
}

static int lpc_ensure_object_capacity(size_t index)
{
    return lpc_grow_array((void **)&g_lpc_objects, &g_lpc_object_capacity, index,
                          MYOS_LPC_OBJECT_INITIAL_SLOTS, sizeof(*g_lpc_objects));
}

static int lpc_ensure_handle_capacity(size_t index)
{
    return lpc_grow_array((void **)&g_lpc_handles, &g_lpc_handle_capacity, index,
                          MYOS_LPC_HANDLE_INITIAL_SLOTS, sizeof(*g_lpc_handles));
}

static int lpc_ensure_pending_capacity(size_t index)
{
    return lpc_grow_array((void **)&g_lpc_pending, &g_lpc_pending_capacity, index,
                          MYOS_LPC_PENDING_INITIAL_SLOTS, sizeof(*g_lpc_pending));
}

static void lpc_lock(void)
{
    while (__sync_lock_test_and_set(&g_lpc_lock, 1)) myos_task_yield();
}

static void lpc_unlock(void)
{
    __sync_lock_release(&g_lpc_lock);
}

static int lpc_name_equal(const char *a, const char *b)
{
    int i;
    if (!a || !b) return 0;
    for (i = 0; i < MYOS_LPC_QUEUE_NAME_MAX; ++i) {
        if (a[i] != b[i]) return 0;
        if (!a[i]) return 1;
    }
    return 1;
}

static void lpc_copy_name(char *dst, int dst_len, const char *src)
{
    int i;
    if (!dst || dst_len <= 0) return;
    if (!src) {
        dst[0] = 0;
        return;
    }
    for (i = 0; i < dst_len - 1 && src[i]; ++i) dst[i] = src[i];
    dst[i] = 0;
}

static void lpc_append_hex32(char *dst, int dst_len, ULONG value)
{
    static const char hex[] = "0123456789abcdef";
    int i;
    if (!dst || dst_len < 9) return;
    for (i = 0; i < 8; ++i) {
        dst[i] = hex[(value >> ((7 - i) * 4)) & 0x0f];
    }
    dst[8] = 0;
}

static uint64_t lpc_hash_name64(const char *name)
{
    uint64_t hash = 1469598103934665603ULL;
    while (name && *name) {
        hash ^= (unsigned char)*name++;
        hash *= 1099511628211ULL;
    }
    return hash ? hash : 1ULL;
}

static void lpc_build_connection_queue_name(const char *object_name, char *out)
{
    uint64_t hash = lpc_hash_name64(object_name ? object_name : "");
    char hi[9], lo[9];

    lpc_append_hex32(hi, sizeof(hi), (ULONG)(hash >> 32));
    lpc_append_hex32(lo, sizeof(lo), (ULONG)hash);

    out[0] = 'l'; out[1] = 'p'; out[2] = 'c'; out[3] = '_';
    out[4] = hi[0]; out[5] = hi[1]; out[6] = hi[2]; out[7] = hi[3];
    out[8] = hi[4]; out[9] = hi[5]; out[10] = hi[6]; out[11] = hi[7];
    out[12] = '_';
    out[13] = lo[0]; out[14] = lo[1]; out[15] = lo[2]; out[16] = lo[3];
    out[17] = lo[4]; out[18] = lo[5]; out[19] = lo[6]; out[20] = lo[7];
    out[21] = 0;
}

static void lpc_build_unique_queue_name(const char *prefix, char *out)
{
    ULONG seq = (ULONG)__atomic_add_fetch(&g_lpc_seq, 1, __ATOMIC_SEQ_CST);
    ULONG pid = (ULONG)myos_get_pid();
    char pid_hex[9], seq_hex[9];
    int i = 0, j = 0;

    lpc_append_hex32(pid_hex, sizeof(pid_hex), pid);
    lpc_append_hex32(seq_hex, sizeof(seq_hex), seq);

    while (prefix && prefix[j] && i < MYOS_LPC_QUEUE_NAME_MAX - 1) out[i++] = prefix[j++];
    if (i < MYOS_LPC_QUEUE_NAME_MAX - 1) out[i++] = '_';
    for (j = 0; j < 4 && i < MYOS_LPC_QUEUE_NAME_MAX - 1; ++j) out[i++] = pid_hex[4 + j];
    if (i < MYOS_LPC_QUEUE_NAME_MAX - 1) out[i++] = '_';
    for (j = 0; j < 8 && i < MYOS_LPC_QUEUE_NAME_MAX - 1; ++j) out[i++] = seq_hex[j];
    out[i] = 0;
}

static void lpc_ustr_to_ascii(PCUNICODE_STRING us, char *out, int out_len)
{
    int i, chars;
    if (!out || out_len <= 0) return;
    out[0] = 0;
    if (!us || !us->Buffer || !us->Length) return;
    chars = (int)(us->Length / sizeof(WCHAR));
    if (chars >= out_len) chars = out_len - 1;
    for (i = 0; i < chars; ++i) out[i] = (char)(us->Buffer[i] & 0xff);
    out[chars] = 0;
}

static int lpc_fill_nt_name(const char *name, WCHAR *out, size_t out_chars)
{
    size_t i;
    if (!out || !out_chars) return -1;
    out[0] = 0;
    if (!name) return 0;
    for (i = 0; name[i] && i + 1 < out_chars; ++i) out[i] = (WCHAR)(unsigned char)name[i];
    out[i] = 0;
    return 0;
}

static int lpc_qref_find_by_name(const char *name)
{
    size_t i;
    for (i = 0; i < g_lpc_qref_capacity; ++i) {
        if (g_lpc_qrefs[i].used && lpc_name_equal(g_lpc_qrefs[i].name, name)) return i;
    }
    return -1;
}

static int lpc_qref_retain_named(const char *name, int create_if_missing, int *qid_out)
{
    int idx, qid;
    size_t capacity;

    if (!name || !name[0]) return -1;
    idx = lpc_qref_find_by_name(name);
    if (idx >= 0) {
        g_lpc_qrefs[idx].refs++;
        if (qid_out) *qid_out = g_lpc_qrefs[idx].qid;
        return 0;
    }

    qid = create_if_missing ? myos_msgq_create(name) : myos_msgq_open(name);
    if (qid < 0) return -1;

    if (!lpc_ensure_qref_capacity(MYOS_LPC_QREF_INITIAL_SLOTS - 1)) {
        myos_msgq_close(qid);
        return -1;
    }
    capacity = g_lpc_qref_capacity;
    for (idx = 0; (size_t)idx < capacity; ++idx) {
        if (!g_lpc_qrefs[idx].used) {
            g_lpc_qrefs[idx].used = 1;
            g_lpc_qrefs[idx].qid = qid;
            g_lpc_qrefs[idx].refs = 1;
            lpc_copy_name(g_lpc_qrefs[idx].name, sizeof(g_lpc_qrefs[idx].name), name);
            if (qid_out) *qid_out = qid;
            return 0;
        }
    }
    if (lpc_ensure_qref_capacity(capacity)) {
        idx = (int)capacity;
        g_lpc_qrefs[idx].used = 1;
        g_lpc_qrefs[idx].qid = qid;
        g_lpc_qrefs[idx].refs = 1;
        lpc_copy_name(g_lpc_qrefs[idx].name, sizeof(g_lpc_qrefs[idx].name), name);
        if (qid_out) *qid_out = qid;
        return 0;
    }

    myos_msgq_close(qid);
    return -1;
}

static void lpc_qref_release_named(const char *name)
{
    int idx = lpc_qref_find_by_name(name);
    if (idx < 0) return;
    if (--g_lpc_qrefs[idx].refs <= 0) {
        myos_msgq_close(g_lpc_qrefs[idx].qid);
        memset(&g_lpc_qrefs[idx], 0, sizeof(g_lpc_qrefs[idx]));
    }
}

static int lpc_object_alloc(void)
{
    size_t i;

    if (!lpc_ensure_object_capacity(MYOS_LPC_OBJECT_INITIAL_SLOTS - 1)) return -1;
    for (i = 0; i < g_lpc_object_capacity; ++i) {
        if (!g_lpc_objects[i].used) {
            memset(&g_lpc_objects[i], 0, sizeof(g_lpc_objects[i]));
            g_lpc_objects[i].used = 1;
            g_lpc_objects[i].refcount = 1;
            return (int)i;
        }
    }
    if (lpc_ensure_object_capacity(g_lpc_object_capacity)) {
        i = g_lpc_object_capacity / 2;
        while (i < g_lpc_object_capacity && g_lpc_objects[i].used) i++;
        if (i < g_lpc_object_capacity) {
            memset(&g_lpc_objects[i], 0, sizeof(g_lpc_objects[i]));
            g_lpc_objects[i].used = 1;
            g_lpc_objects[i].refcount = 1;
            return (int)i;
        }
    }
    return -1;
}

static int lpc_handle_alloc(int object_id)
{
    size_t i;

    if (!lpc_ensure_handle_capacity(MYOS_LPC_HANDLE_INITIAL_SLOTS - 1)) return -1;
    for (i = 0; i < g_lpc_handle_capacity; ++i) {
        if (!g_lpc_handles[i].used) {
            g_lpc_handles[i].used = 1;
            g_lpc_handles[i].object_id = object_id;
            return (int)i;
        }
    }
    if (lpc_ensure_handle_capacity(g_lpc_handle_capacity)) {
        i = g_lpc_handle_capacity / 2;
        while (i < g_lpc_handle_capacity && g_lpc_handles[i].used) i++;
        if (i < g_lpc_handle_capacity) {
            g_lpc_handles[i].used = 1;
            g_lpc_handles[i].object_id = object_id;
            return (int)i;
        }
    }
    return -1;
}

static HANDLE lpc_slot_to_handle(int slot)
{
    if (slot < 0 || slot >= (int)MYOS_NTH_LPC_SLOTS) return INVALID_HANDLE_VALUE;
    return (HANDLE)myos_nth_make(MYOS_NT_LPC_HANDLE_BASE, (uint32_t)slot);
}

static int lpc_handle_to_slot(HANDLE handle)
{
    return myos_nth_index(handle, MYOS_NT_LPC_HANDLE_BASE, MYOS_NTH_LPC_SLOTS);
}

static lpc_object_t *lpc_get_object(HANDLE handle)
{
    int slot = lpc_handle_to_slot(handle);
    int object_id;

    if (slot < 0 || (size_t)slot >= g_lpc_handle_capacity || !g_lpc_handles[slot].used) return NULL;
    object_id = g_lpc_handles[slot].object_id;
    if (object_id < 0 || (size_t)object_id >= g_lpc_object_capacity) return NULL;
    if (!g_lpc_objects[object_id].used) return NULL;
    return &g_lpc_objects[object_id];
}

static void lpc_object_release(int object_id)
{
    lpc_object_t *object;
    if (object_id < 0 || (size_t)object_id >= g_lpc_object_capacity) return;
    object = &g_lpc_objects[object_id];
    if (!object->used) return;
    if (--object->refcount > 0) return;
    if (object->queue_name[0]) lpc_qref_release_named(object->queue_name);
    if (object->reply_queue_name[0]) lpc_qref_release_named(object->reply_queue_name);
    memset(object, 0, sizeof(*object));
}

static int lpc_message_total_length(const PORT_MESSAGE_NPF *msg)
{
    ULONG data_len, total_len;

    if (!msg) return -1;
    data_len = (USHORT)msg->u1.s1.DataLength;
    total_len = (USHORT)msg->u1.s1.TotalLength;
    if (total_len < sizeof(*msg)) total_len = sizeof(*msg) + data_len;
    if (total_len < sizeof(*msg) || total_len > MYOS_LPC_MAX_MESSAGE_SIZE) return -1;
    if (data_len > total_len - sizeof(*msg)) return -1;
    return (int)total_len;
}

static NTSTATUS lpc_copy_message_in(const PORT_MESSAGE_NPF *src, unsigned short forced_type,
                                    unsigned char *dst, ULONG max_len, ULONG *out_len)
{
    int total_len = lpc_message_total_length(src);
    PORT_MESSAGE_NPF *copy;

    if (total_len < 0) return STATUS_INVALID_PARAMETER;
    if ((ULONG)total_len > max_len) return STATUS_PORT_MESSAGE_TOO_LONG;

    memcpy(dst, src, (size_t)total_len);
    copy = (PORT_MESSAGE_NPF *)dst;
    copy->u2.s2.Type = forced_type;
    copy->u2.s2.DataInfoOffset = 0;
    copy->u1.s1.TotalLength = (CSHORT_NPF)total_len;
    copy->ClientId.UniqueProcess = (HANDLE)(uintptr_t)myos_get_pid();
    copy->ClientId.UniqueThread = (HANDLE)(uintptr_t)myos_thread_self();
    if (out_len) *out_len = (ULONG)total_len;
    return STATUS_SUCCESS;
}

static NTSTATUS lpc_copy_message_out(PORT_MESSAGE_NPF *dst, const unsigned char *src, ULONG len)
{
    if (!dst || !src || len < sizeof(PORT_MESSAGE_NPF) || len > MYOS_LPC_MAX_MESSAGE_SIZE)
        return STATUS_INVALID_PARAMETER;
    memcpy(dst, src, len);
    return STATUS_SUCCESS;
}

static int lpc_pending_store(int connection_object_id, ULONG message_id, const char *client_reply_queue)
{
    size_t i;

    if (!lpc_ensure_pending_capacity(MYOS_LPC_PENDING_INITIAL_SLOTS - 1)) return -1;
    for (i = 0; i < g_lpc_pending_capacity; ++i) {
        if (!g_lpc_pending[i].used) {
            g_lpc_pending[i].used = 1;
            g_lpc_pending[i].connection_object_id = connection_object_id;
            g_lpc_pending[i].message_id = message_id;
            lpc_copy_name(g_lpc_pending[i].client_reply_queue, sizeof(g_lpc_pending[i].client_reply_queue),
                          client_reply_queue);
            return (int)i;
        }
    }
    if (lpc_ensure_pending_capacity(g_lpc_pending_capacity)) {
        i = g_lpc_pending_capacity / 2;
        while (i < g_lpc_pending_capacity && g_lpc_pending[i].used) i++;
        if (i < g_lpc_pending_capacity) {
            g_lpc_pending[i].used = 1;
            g_lpc_pending[i].connection_object_id = connection_object_id;
            g_lpc_pending[i].message_id = message_id;
            lpc_copy_name(g_lpc_pending[i].client_reply_queue,
                          sizeof(g_lpc_pending[i].client_reply_queue),
                          client_reply_queue);
            return (int)i;
        }
    }
    return -1;
}

static int lpc_pending_find(int connection_object_id, ULONG message_id)
{
    size_t i;
    for (i = 0; i < g_lpc_pending_capacity; ++i) {
        if (!g_lpc_pending[i].used) continue;
        if (g_lpc_pending[i].connection_object_id != connection_object_id) continue;
        if (g_lpc_pending[i].message_id != message_id) continue;
        return (int)i;
    }
    return -1;
}

static void lpc_pending_clear(int idx)
{
    if (idx < 0 || (size_t)idx >= g_lpc_pending_capacity) return;
    memset(&g_lpc_pending[idx], 0, sizeof(g_lpc_pending[idx]));
}

int ntdll_lpc_handle_in_range(HANDLE handle)
{
    return lpc_get_object(handle) != NULL;
}

int ntdll_lpc_get_nt_name(HANDLE handle, WCHAR *out, size_t out_chars)
{
    lpc_object_t *object = lpc_get_object(handle);
    if (!object) return -1;
    return lpc_fill_nt_name(object->object_name, out, out_chars);
}

int ntdll_lpc_get_handle_inherit(HANDLE handle, int *inherit_out)
{
    lpc_object_t *object = lpc_get_object(handle);
    if (!object) return -1;
    if (inherit_out) *inherit_out = object->inherit;
    return 0;
}

NTSTATUS ntdll_lpc_set_handle_inherit(HANDLE handle, int inherit)
{
    lpc_object_t *object = lpc_get_object(handle);
    if (!object) return STATUS_INVALID_HANDLE;
    object->inherit = inherit ? 1 : 0;
    return STATUS_SUCCESS;
}

NTSTATUS ntdll_lpc_duplicate_handle(HANDLE handle, HANDLE *out_handle)
{
    lpc_object_t *object;
    int slot;

    if (!out_handle) return STATUS_INVALID_PARAMETER;
    lpc_lock();
    object = lpc_get_object(handle);
    if (!object) {
        lpc_unlock();
        return STATUS_INVALID_HANDLE;
    }
    slot = lpc_handle_alloc((int)(object - g_lpc_objects));
    if (slot < 0) {
        lpc_unlock();
        return STATUS_NO_MEMORY;
    }
    object->refcount++;
    *out_handle = lpc_slot_to_handle(slot);
    lpc_unlock();
    return STATUS_SUCCESS;
}

NTSTATUS ntdll_lpc_close_handle(HANDLE handle)
{
    int slot, object_id;

    lpc_lock();
    slot = lpc_handle_to_slot(handle);
    if (slot < 0 || (size_t)slot >= g_lpc_handle_capacity || !g_lpc_handles[slot].used) {
        lpc_unlock();
        return STATUS_INVALID_HANDLE;
    }
    object_id = g_lpc_handles[slot].object_id;
    memset(&g_lpc_handles[slot], 0, sizeof(g_lpc_handles[slot]));
    lpc_object_release(object_id);
    lpc_unlock();
    return STATUS_SUCCESS;
}

static NTSTATUS lpc_recv_packet(int qid, ULONG type_filter, lpc_packet_t *packet)
{
    uint32_t rtype = 0;
    int got;
    got = myos_msgq_recv(qid, type_filter, packet, sizeof(*packet), &rtype, NULL);
    if (got < 0) return STATUS_PORT_DISCONNECTED;
    if ((ULONG)got < sizeof(*packet) - MYOS_LPC_MAX_MESSAGE_SIZE) return STATUS_UNSUCCESSFUL;
    packet->kind = rtype;
    return STATUS_SUCCESS;
}

static NTSTATUS lpc_try_recv_packet(int qid, ULONG type_filter, lpc_packet_t *packet)
{
    uint32_t rtype = 0;
    int got;
    got = myos_msgq_try_recv(qid, type_filter, packet, sizeof(*packet), &rtype, NULL);
    if (got == 0) return STATUS_TIMEOUT;
    if (got < 0) return STATUS_PORT_DISCONNECTED;
    if ((ULONG)got < sizeof(*packet) - MYOS_LPC_MAX_MESSAGE_SIZE) return STATUS_UNSUCCESSFUL;
    packet->kind = rtype;
    return STATUS_SUCCESS;
}

static uint32_t lpc_timeout_to_ms(const LARGE_INTEGER *timeout)
{
    int64_t interval;

    if (!timeout) return INFINITE;
    interval = timeout->QuadPart;
    if (interval < 0) return (uint32_t)((-interval) / 10000);
    if (interval == 0) return 0;
    return 10;
}

static NTSTATUS lpc_recv_packet_timeout(
    int qid, ULONG type_filter, lpc_packet_t *packet, const LARGE_INTEGER *timeout)
{
    NTSTATUS status;
    uint32_t remaining_ms;

    if (!timeout) return lpc_recv_packet(qid, type_filter, packet);

    remaining_ms = lpc_timeout_to_ms(timeout);
    for (;;)
    {
        status = lpc_try_recv_packet(qid, type_filter, packet);
        if (status != STATUS_TIMEOUT) return status;
        if (!remaining_ms) return STATUS_TIMEOUT;
        myos_sleep(1);
        if (remaining_ms != INFINITE) remaining_ms--;
    }
}

static NTSTATUS lpc_message_data_span(
    PORT_MESSAGE_NPF *message, ULONG data_entry_index, unsigned char **data_ptr, ULONG *data_len)
{
    ULONG data_offset;
    ULONG available_len;
    int total_len;

    if (!message || !data_ptr || !data_len) return STATUS_INVALID_PARAMETER;
    if (data_entry_index != 0) return STATUS_INVALID_PARAMETER;

    total_len = lpc_message_total_length(message);
    if (total_len < 0) return STATUS_INVALID_PARAMETER;

    data_offset = (USHORT)message->u2.s2.DataInfoOffset;
    if (!data_offset) data_offset = sizeof(*message);
    if (data_offset < sizeof(*message) || data_offset > (ULONG)total_len)
        return STATUS_INVALID_PARAMETER;

    available_len = (ULONG)total_len - data_offset;
    if (available_len > (USHORT)message->u1.s1.DataLength)
        available_len = (USHORT)message->u1.s1.DataLength;

    *data_ptr = ((unsigned char *)message) + data_offset;
    *data_len = available_len;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtCreatePort(
    HANDLE *PortHandle, OBJECT_ATTRIBUTES *ObjectAttributes,
    ULONG MaxConnectionInfoLength, ULONG MaxMessageLength, ULONG *MaxPoolUsage)
{
    if (PortHandle) *PortHandle = 0;
    char object_name[MYOS_LPC_OBJECT_NAME_MAX];
    char queue_name[MYOS_LPC_QUEUE_NAME_MAX];
    int object_id, handle_slot, qid;
    lpc_object_t *object;

    DBG_ENTER("NTDLL", "NtCreatePort");
    DBG_ARG_HEX("PortHandle", PortHandle);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_UINT("MaxConnectionInfoLength", MaxConnectionInfoLength);
    DBG_SEP(); DBG_ARG_UINT("MaxMessageLength", MaxMessageLength);
    DBG_SEP(); DBG_ARG_HEX("MaxPoolUsage", MaxPoolUsage);
    DBG_END_ARGS();

    if (!PortHandle || !ObjectAttributes || !ObjectAttributes->ObjectName)
        return STATUS_INVALID_PARAMETER;

    lpc_ustr_to_ascii(ObjectAttributes->ObjectName, object_name, sizeof(object_name));
    if (!object_name[0]) return STATUS_INVALID_PARAMETER;
    lpc_build_connection_queue_name(object_name, queue_name);

    lpc_lock();
    if (lpc_qref_retain_named(queue_name, 1, &qid) < 0) {
        lpc_unlock();
        return STATUS_NO_MEMORY;
    }
    object_id = lpc_object_alloc();
    if (object_id < 0) {
        lpc_qref_release_named(queue_name);
        lpc_unlock();
        return STATUS_NO_MEMORY;
    }
    object = &g_lpc_objects[object_id];
    object->kind = LPC_OBJECT_CONNECTION_PORT;
    object->qid = qid;
    object->max_conn_info_len = MaxConnectionInfoLength;
    object->max_message_len = MaxMessageLength ? MaxMessageLength : PORT_MAXIMUM_MESSAGE_LENGTH;
    object->inherit = (ObjectAttributes->Attributes & OBJ_INHERIT) ? 1 : 0;
    lpc_copy_name(object->object_name, sizeof(object->object_name), object_name);
    lpc_copy_name(object->queue_name, sizeof(object->queue_name), queue_name);

    handle_slot = lpc_handle_alloc(object_id);
    if (handle_slot < 0) {
        lpc_object_release(object_id);
        lpc_unlock();
        return STATUS_NO_MEMORY;
    }
    *PortHandle = lpc_slot_to_handle(handle_slot);
    if (MaxPoolUsage) *MaxPoolUsage = 0;
    lpc_unlock();
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtListenPort(HANDLE PortHandle, PORT_MESSAGE_NPF *ConnectionRequest)
{
    lpc_object_t *object;
    lpc_packet_t packet;
    NTSTATUS status;

    DBG_ENTER("NTDLL", "NtListenPort");
    DBG_ARG_HEX("PortHandle", PortHandle);
    DBG_SEP(); DBG_ARG_HEX("ConnectionRequest", ConnectionRequest);
    DBG_END_ARGS();

    if (!ConnectionRequest) return STATUS_INVALID_PARAMETER;

    lpc_lock();
    object = lpc_get_object(PortHandle);
    if (!object || object->kind != LPC_OBJECT_CONNECTION_PORT) {
        lpc_unlock();
        return STATUS_INVALID_HANDLE;
    }
    lpc_unlock();

    status = lpc_recv_packet(object->qid, LPC_PACKET_CONNECT_REQ, &packet);
    if (status != STATUS_SUCCESS) return status;
    if (packet.message_size > MYOS_LPC_MAX_MESSAGE_SIZE) return STATUS_PORT_MESSAGE_TOO_LONG;
    status = lpc_copy_message_out(ConnectionRequest, packet.message, packet.message_size);
    if (status != STATUS_SUCCESS) return status;

    lpc_lock();
    if (lpc_pending_store((int)(object - g_lpc_objects), ConnectionRequest->MessageId, packet.queue_name) < 0) {
        lpc_unlock();
        return STATUS_NO_MEMORY;
    }
    lpc_unlock();
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtAcceptConnectPort(
    HANDLE *PortHandle, void *PortContext, PORT_MESSAGE_NPF *ConnectionRequest,
    UCHAR AcceptConnection, void *ServerView, void *ClientView)
{
    if (PortHandle) *PortHandle = 0;
    int pending_idx, object_id, handle_slot, server_qid, reply_qid;
    lpc_object_t *server_object;
    char server_queue_name[MYOS_LPC_QUEUE_NAME_MAX];
    NTSTATUS status = STATUS_SUCCESS;

    DBG_ENTER("NTDLL", "NtAcceptConnectPort");
    DBG_ARG_HEX("PortHandle", PortHandle);
    DBG_SEP(); DBG_ARG_HEX("PortContext", PortContext);
    DBG_SEP(); DBG_ARG_HEX("ConnectionRequest", ConnectionRequest);
    DBG_SEP(); DBG_ARG_UINT("AcceptConnection", AcceptConnection);
    DBG_SEP(); DBG_ARG_HEX("ServerView", ServerView);
    DBG_SEP(); DBG_ARG_HEX("ClientView", ClientView);
    DBG_END_ARGS();

    (void)ServerView;
    if (ClientView) memset(ClientView, 0, sizeof(ULONG) * 3);
    if (!ConnectionRequest) return STATUS_INVALID_PARAMETER;

    lpc_lock();
    pending_idx = lpc_pending_find(-1, 0);
    (void)pending_idx;
    lpc_unlock();

    lpc_lock();
    for (pending_idx = 0; (size_t)pending_idx < g_lpc_pending_capacity; ++pending_idx) {
        if (!g_lpc_pending[pending_idx].used) continue;
        if (g_lpc_pending[pending_idx].message_id == ConnectionRequest->MessageId) break;
    }
    if ((size_t)pending_idx >= g_lpc_pending_capacity) {
        lpc_unlock();
        return STATUS_INVALID_PARAMETER;
    }

    if (!AcceptConnection) {
        lpc_packet_t reply_packet;
        int tmp_qid;

        if (lpc_qref_retain_named(g_lpc_pending[pending_idx].client_reply_queue, 0, &tmp_qid) < 0) {
            lpc_pending_clear(pending_idx);
            lpc_unlock();
            return STATUS_PORT_CONNECTION_REFUSED;
        }

        memset(&reply_packet, 0, sizeof(reply_packet));
        reply_packet.kind = LPC_PACKET_CONNECT_REPLY;
        reply_packet.max_message_length = 0;
        ((PORT_MESSAGE_NPF *)reply_packet.message)->u2.s2.Type = LPC_CONNECTION_REFUSED_NPF;
        reply_packet.message_size = sizeof(PORT_MESSAGE_NPF);
        myos_msgq_send(tmp_qid, reply_packet.kind, &reply_packet, sizeof(reply_packet));
        lpc_qref_release_named(g_lpc_pending[pending_idx].client_reply_queue);
        lpc_pending_clear(pending_idx);
        lpc_unlock();
        return STATUS_SUCCESS;
    }

    if (lpc_qref_retain_named(g_lpc_pending[pending_idx].client_reply_queue, 0, &reply_qid) < 0) {
        lpc_pending_clear(pending_idx);
        lpc_unlock();
        return STATUS_PORT_DISCONNECTED;
    }

    lpc_build_unique_queue_name("lpcsrv", server_queue_name);
    if (lpc_qref_retain_named(server_queue_name, 1, &server_qid) < 0) {
        lpc_qref_release_named(g_lpc_pending[pending_idx].client_reply_queue);
        lpc_pending_clear(pending_idx);
        lpc_unlock();
        return STATUS_NO_MEMORY;
    }

    object_id = lpc_object_alloc();
    if (object_id < 0) {
        lpc_qref_release_named(server_queue_name);
        lpc_qref_release_named(g_lpc_pending[pending_idx].client_reply_queue);
        lpc_pending_clear(pending_idx);
        lpc_unlock();
        return STATUS_NO_MEMORY;
    }

    server_object = &g_lpc_objects[object_id];
    server_object->kind = LPC_OBJECT_SERVER_COMM_PORT;
    server_object->qid = server_qid;
    server_object->reply_qid = reply_qid;
    server_object->accept_complete_needed = 1;
    server_object->port_context = (ULONG_PTR)PortContext;
    server_object->pending_reply_msgid = 0;
    server_object->max_message_len = MYOS_LPC_MAX_MESSAGE_SIZE;
    lpc_copy_name(server_object->reply_queue_name, sizeof(server_object->reply_queue_name),
                  g_lpc_pending[pending_idx].client_reply_queue);
    lpc_copy_name(server_object->queue_name, sizeof(server_object->queue_name), server_queue_name);
    server_object->inherit = 0;
    server_object->connect_reply_size = 0;
    lpc_copy_message_in(ConnectionRequest, LPC_CONNECTION_REQUEST_NPF,
                        server_object->connect_reply_message,
                        sizeof(server_object->connect_reply_message),
                        &server_object->connect_reply_size);

    handle_slot = lpc_handle_alloc(object_id);
    if (handle_slot < 0) {
        lpc_object_release(object_id);
        lpc_pending_clear(pending_idx);
        lpc_unlock();
        return STATUS_NO_MEMORY;
    }

    if (PortHandle) *PortHandle = lpc_slot_to_handle(handle_slot);
    lpc_pending_clear(pending_idx);
    lpc_unlock();
    return status;
}

NTSTATUS __stdcall NtCompleteConnectPort(HANDLE PortHandle)
{
    lpc_object_t *object;
    lpc_packet_t packet;

    DBG_ENTER("NTDLL", "NtCompleteConnectPort");
    DBG_ARG_HEX("PortHandle", PortHandle);
    DBG_END_ARGS();

    lpc_lock();
    object = lpc_get_object(PortHandle);
    if (!object || object->kind != LPC_OBJECT_SERVER_COMM_PORT || !object->accept_complete_needed) {
        lpc_unlock();
        return STATUS_INVALID_HANDLE;
    }

    memset(&packet, 0, sizeof(packet));
    packet.kind = LPC_PACKET_CONNECT_REPLY;
    packet.max_message_length = object->max_message_len;
    lpc_copy_name(packet.queue_name, sizeof(packet.queue_name), object->queue_name);
    packet.message_size = object->connect_reply_size;
    memcpy(packet.message, object->connect_reply_message, packet.message_size);

    if (myos_msgq_send(object->reply_qid, packet.kind, &packet, sizeof(packet)) < 0) {
        lpc_unlock();
        return STATUS_PORT_DISCONNECTED;
    }

    object->accept_complete_needed = 0;
    lpc_unlock();
    return STATUS_SUCCESS;
}

static NTSTATUS lpc_connect_common(
    HANDLE *PortHandle, PUNICODE_STRING PortName,
    ULONG *MaxMessageLength, void *ConnectionInformation,
    ULONG *ConnectionInformationLength)
{
    char object_name[MYOS_LPC_OBJECT_NAME_MAX];
    char conn_queue_name[MYOS_LPC_QUEUE_NAME_MAX];
    char reply_queue_name[MYOS_LPC_QUEUE_NAME_MAX];
    int conn_qid, reply_qid, server_qid, object_id, handle_slot;
    ULONG conn_len = 0;
    unsigned char connect_message[MYOS_LPC_MAX_MESSAGE_SIZE];
    PORT_MESSAGE_NPF *connect_port = (PORT_MESSAGE_NPF *)connect_message;
    lpc_packet_t packet;
    lpc_object_t *object;
    NTSTATUS status;

    if (!PortHandle || !PortName) return STATUS_INVALID_PARAMETER;
    lpc_ustr_to_ascii(PortName, object_name, sizeof(object_name));
    if (!object_name[0]) return STATUS_INVALID_PARAMETER;
    lpc_build_connection_queue_name(object_name, conn_queue_name);

    lpc_lock();
    if (lpc_qref_retain_named(conn_queue_name, 0, &conn_qid) < 0) {
        lpc_unlock();
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }

    lpc_build_unique_queue_name("lpcclt", reply_queue_name);
    if (lpc_qref_retain_named(reply_queue_name, 1, &reply_qid) < 0) {
        lpc_qref_release_named(conn_queue_name);
        lpc_unlock();
        return STATUS_NO_MEMORY;
    }
    lpc_unlock();

    memset(connect_message, 0, sizeof(connect_message));
    if (ConnectionInformationLength) conn_len = *ConnectionInformationLength;
    if (conn_len > MYOS_LPC_MAX_MESSAGE_SIZE - sizeof(PORT_MESSAGE_NPF))
        conn_len = MYOS_LPC_MAX_MESSAGE_SIZE - sizeof(PORT_MESSAGE_NPF);
    if (ConnectionInformation && conn_len)
        memcpy(connect_message + sizeof(PORT_MESSAGE_NPF), ConnectionInformation, conn_len);

    connect_port->u1.s1.DataLength = (CSHORT_NPF)conn_len;
    connect_port->u1.s1.TotalLength = (CSHORT_NPF)(sizeof(PORT_MESSAGE_NPF) + conn_len);
    connect_port->u2.s2.Type = LPC_CONNECTION_REQUEST_NPF;
    connect_port->ClientId.UniqueProcess = (HANDLE)(uintptr_t)myos_get_pid();
    connect_port->ClientId.UniqueThread = (HANDLE)(uintptr_t)myos_thread_self();
    connect_port->MessageId = (ULONG)__atomic_add_fetch(&g_lpc_seq, 1, __ATOMIC_SEQ_CST);
    connect_port->ClientViewSize = 0;

    memset(&packet, 0, sizeof(packet));
    packet.kind = LPC_PACKET_CONNECT_REQ;
    packet.max_message_length = 0;
    packet.message_size = (ULONG)connect_port->u1.s1.TotalLength;
    lpc_copy_name(packet.queue_name, sizeof(packet.queue_name), reply_queue_name);
    memcpy(packet.message, connect_message, packet.message_size);

    if (myos_msgq_send(conn_qid, packet.kind, &packet, sizeof(packet)) < 0) {
        lpc_lock();
        lpc_qref_release_named(reply_queue_name);
        lpc_qref_release_named(conn_queue_name);
        lpc_unlock();
        return STATUS_PORT_DISCONNECTED;
    }

    status = lpc_recv_packet(reply_qid, LPC_PACKET_CONNECT_REPLY, &packet);
    if (status != STATUS_SUCCESS) {
        lpc_lock();
        lpc_qref_release_named(reply_queue_name);
        lpc_qref_release_named(conn_queue_name);
        lpc_unlock();
        return status;
    }

    if (((PORT_MESSAGE_NPF *)packet.message)->u2.s2.Type == LPC_CONNECTION_REFUSED_NPF) {
        lpc_lock();
        lpc_qref_release_named(reply_queue_name);
        lpc_qref_release_named(conn_queue_name);
        lpc_unlock();
        return STATUS_PORT_CONNECTION_REFUSED;
    }

    lpc_lock();
    if (lpc_qref_retain_named(packet.queue_name, 0, &server_qid) < 0) {
        lpc_qref_release_named(reply_queue_name);
        lpc_qref_release_named(conn_queue_name);
        lpc_unlock();
        return STATUS_PORT_DISCONNECTED;
    }

    object_id = lpc_object_alloc();
    if (object_id < 0) {
        lpc_qref_release_named(packet.queue_name);
        lpc_qref_release_named(reply_queue_name);
        lpc_qref_release_named(conn_queue_name);
        lpc_unlock();
        return STATUS_NO_MEMORY;
    }

    object = &g_lpc_objects[object_id];
    object->kind = LPC_OBJECT_CLIENT_COMM_PORT;
    object->qid = server_qid;
    object->reply_qid = reply_qid;
    object->inherit = 0;
    object->max_message_len = packet.max_message_length ? packet.max_message_length : PORT_MAXIMUM_MESSAGE_LENGTH;
    lpc_copy_name(object->object_name, sizeof(object->object_name), object_name);
    lpc_copy_name(object->queue_name, sizeof(object->queue_name), packet.queue_name);
    lpc_copy_name(object->reply_queue_name, sizeof(object->reply_queue_name), reply_queue_name);

    handle_slot = lpc_handle_alloc(object_id);
    if (handle_slot < 0) {
        lpc_object_release(object_id);
        lpc_qref_release_named(conn_queue_name);
        lpc_unlock();
        return STATUS_NO_MEMORY;
    }

    *PortHandle = lpc_slot_to_handle(handle_slot);
    if (MaxMessageLength) *MaxMessageLength = object->max_message_len;
    if (ConnectionInformationLength) *ConnectionInformationLength =
        packet.message_size > sizeof(PORT_MESSAGE_NPF) ?
        (packet.message_size - sizeof(PORT_MESSAGE_NPF)) : 0;
    if (ConnectionInformation && ConnectionInformationLength && *ConnectionInformationLength) {
        memcpy(ConnectionInformation,
               packet.message + sizeof(PORT_MESSAGE_NPF),
               *ConnectionInformationLength);
    }

    lpc_qref_release_named(conn_queue_name);
    lpc_unlock();
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtConnectPort(
    HANDLE *PortHandle, PUNICODE_STRING PortName, SECURITY_QUALITY_OF_SERVICE_NPF *SecurityQos,
    void *ClientView, void *ServerView, ULONG *MaxMessageLength,
    void *ConnectionInformation, ULONG *ConnectionInformationLength)
{
    if (PortHandle) *PortHandle = 0;
    DBG_ENTER("NTDLL", "NtConnectPort");
    DBG_ARG_HEX("PortHandle", PortHandle);
    DBG_SEP(); DBG_ARG_HEX("PortName", PortName);
    DBG_SEP(); DBG_ARG_HEX("SecurityQos", SecurityQos);
    DBG_SEP(); DBG_ARG_HEX("ClientView", ClientView);
    DBG_SEP(); DBG_ARG_HEX("ServerView", ServerView);
    DBG_SEP(); DBG_ARG_HEX("MaxMessageLength", MaxMessageLength);
    DBG_SEP(); DBG_ARG_HEX("ConnectionInformation", ConnectionInformation);
    DBG_SEP(); DBG_ARG_HEX("ConnectionInformationLength", ConnectionInformationLength);
    DBG_END_ARGS();

    (void)SecurityQos;
    if (ClientView) memset(ClientView, 0, sizeof(ULONG) * 6);
    if (ServerView) memset(ServerView, 0, sizeof(ULONG) * 3);
    return lpc_connect_common(PortHandle, PortName, MaxMessageLength,
                              ConnectionInformation, ConnectionInformationLength);
}

NTSTATUS __stdcall NtSecureConnectPort(
    HANDLE *PortHandle, PUNICODE_STRING PortName, SECURITY_QUALITY_OF_SERVICE_NPF *SecurityQos,
    void *ClientView, void *ServerSid, void *ServerView, ULONG *MaxMessageLength,
    void *ConnectionInformation, ULONG *ConnectionInformationLength)
{
    if (PortHandle) *PortHandle = 0;
    DBG_ENTER("NTDLL", "NtSecureConnectPort");
    DBG_ARG_HEX("PortHandle", PortHandle);
    DBG_SEP(); DBG_ARG_HEX("PortName", PortName);
    DBG_SEP(); DBG_ARG_HEX("SecurityQos", SecurityQos);
    DBG_SEP(); DBG_ARG_HEX("ClientView", ClientView);
    DBG_SEP(); DBG_ARG_HEX("ServerSid", ServerSid);
    DBG_SEP(); DBG_ARG_HEX("ServerView", ServerView);
    DBG_SEP(); DBG_ARG_HEX("MaxMessageLength", MaxMessageLength);
    DBG_SEP(); DBG_ARG_HEX("ConnectionInformation", ConnectionInformation);
    DBG_SEP(); DBG_ARG_HEX("ConnectionInformationLength", ConnectionInformationLength);
    DBG_END_ARGS();

    (void)ServerSid;
    return NtConnectPort(PortHandle, PortName, SecurityQos, ClientView, ServerView,
                         MaxMessageLength, ConnectionInformation, ConnectionInformationLength);
}

NTSTATUS __stdcall NtRequestPort(HANDLE PortHandle, PORT_MESSAGE_NPF *LpcMessage)
{
    lpc_object_t *object;
    lpc_packet_t packet;
    NTSTATUS status;

    DBG_ENTER("NTDLL", "NtRequestPort");
    DBG_ARG_HEX("PortHandle", PortHandle);
    DBG_SEP(); DBG_ARG_HEX("LpcMessage", LpcMessage);
    DBG_END_ARGS();

    if (!LpcMessage) return STATUS_INVALID_PARAMETER;
    lpc_lock();
    object = lpc_get_object(PortHandle);
    if (!object) {
        lpc_unlock();
        return STATUS_INVALID_HANDLE;
    }
    lpc_unlock();

    memset(&packet, 0, sizeof(packet));
    packet.kind = LPC_PACKET_DATAGRAM;
    status = lpc_copy_message_in(LpcMessage, LPC_DATAGRAM_NPF, packet.message,
                                 sizeof(packet.message), &packet.message_size);
    if (status != STATUS_SUCCESS) return status;
    if (myos_msgq_send(object->qid, packet.kind, &packet, sizeof(packet)) < 0)
        return STATUS_PORT_DISCONNECTED;
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtRequestWaitReplyPort(
    HANDLE PortHandle, PORT_MESSAGE_NPF *LpcRequest, PORT_MESSAGE_NPF *LpcReply)
{
    lpc_object_t *object;
    lpc_packet_t packet;
    PORT_MESSAGE_NPF *request_copy;
    NTSTATUS status;

    DBG_ENTER("NTDLL", "NtRequestWaitReplyPort");
    DBG_ARG_HEX("PortHandle", PortHandle);
    DBG_SEP(); DBG_ARG_HEX("LpcRequest", LpcRequest);
    DBG_SEP(); DBG_ARG_HEX("LpcReply", LpcReply);
    DBG_END_ARGS();

    if (!LpcRequest || !LpcReply) return STATUS_INVALID_PARAMETER;

    lpc_lock();
    object = lpc_get_object(PortHandle);
    if (!object) {
        lpc_unlock();
        return STATUS_INVALID_HANDLE;
    }
    lpc_unlock();

    memset(&packet, 0, sizeof(packet));
    packet.kind = LPC_PACKET_REQUEST;
    status = lpc_copy_message_in(LpcRequest, LPC_REQUEST_NPF, packet.message,
                                 sizeof(packet.message), &packet.message_size);
    if (status != STATUS_SUCCESS) return status;
    request_copy = (PORT_MESSAGE_NPF *)packet.message;
    request_copy->MessageId = (ULONG)__atomic_add_fetch(&g_lpc_seq, 1, __ATOMIC_SEQ_CST);

    if (myos_msgq_send(object->qid, packet.kind, &packet, sizeof(packet)) < 0)
        return STATUS_PORT_DISCONNECTED;

    for (;;) {
        status = lpc_recv_packet(object->reply_qid, LPC_PACKET_REPLY, &packet);
        if (status != STATUS_SUCCESS) return status;
        if (((PORT_MESSAGE_NPF *)packet.message)->MessageId != request_copy->MessageId)
            continue;
        return lpc_copy_message_out(LpcReply, packet.message, packet.message_size);
    }
}

NTSTATUS __stdcall NtReplyPort(HANDLE PortHandle, PORT_MESSAGE_NPF *LpcReply)
{
    lpc_object_t *object;
    lpc_packet_t packet;
    PORT_MESSAGE_NPF *reply_copy;
    NTSTATUS status;

    DBG_ENTER("NTDLL", "NtReplyPort");
    DBG_ARG_HEX("PortHandle", PortHandle);
    DBG_SEP(); DBG_ARG_HEX("LpcReply", LpcReply);
    DBG_END_ARGS();

    if (!LpcReply) return STATUS_INVALID_PARAMETER;

    lpc_lock();
    object = lpc_get_object(PortHandle);
    if (!object) {
        lpc_unlock();
        return STATUS_INVALID_HANDLE;
    }
    if (!object->pending_reply_msgid) {
        lpc_unlock();
        return STATUS_REPLY_MESSAGE_MISMATCH;
    }
    memset(&packet, 0, sizeof(packet));
    packet.kind = LPC_PACKET_REPLY;
    status = lpc_copy_message_in(LpcReply, LPC_REPLY_NPF, packet.message,
                                 sizeof(packet.message), &packet.message_size);
    if (status != STATUS_SUCCESS) {
        lpc_unlock();
        return status;
    }
    reply_copy = (PORT_MESSAGE_NPF *)packet.message;
    reply_copy->MessageId = object->pending_reply_msgid;
    if (myos_msgq_send(object->reply_qid, packet.kind, &packet, sizeof(packet)) < 0) {
        lpc_unlock();
        return STATUS_PORT_DISCONNECTED;
    }
    object->pending_reply_msgid = 0;
    lpc_unlock();
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtReplyWaitReceivePort(
    HANDLE PortHandle, void **PortContext,
    PORT_MESSAGE_NPF *ReplyMessage, PORT_MESSAGE_NPF *ReceiveMessage)
{
    lpc_object_t *object;
    lpc_packet_t packet;
    NTSTATUS status;
    ULONG type_filter = 0;
    int recv_qid;
    lpc_object_kind_t kind;
    ULONG_PTR port_context = 0;

    DBG_ENTER("NTDLL", "NtReplyWaitReceivePort");
    DBG_ARG_HEX("PortHandle", PortHandle);
    DBG_SEP(); DBG_ARG_HEX("PortContext", PortContext);
    DBG_SEP(); DBG_ARG_HEX("ReplyMessage", ReplyMessage);
    DBG_SEP(); DBG_ARG_HEX("ReceiveMessage", ReceiveMessage);
    DBG_END_ARGS();

    if (!ReceiveMessage) return STATUS_INVALID_PARAMETER;
    if (ReplyMessage) {
        status = NtReplyPort(PortHandle, ReplyMessage);
        if (status != STATUS_SUCCESS) return status;
    }

    lpc_lock();
    object = lpc_get_object(PortHandle);
    if (!object) {
        lpc_unlock();
        return STATUS_INVALID_HANDLE;
    }
    recv_qid = object->qid;
    kind = object->kind;
    port_context = object->port_context;
    lpc_unlock();

    if (PortContext) *PortContext = (void *)port_context;
    if (kind == LPC_OBJECT_CONNECTION_PORT) type_filter = LPC_PACKET_CONNECT_REQ;
    status = lpc_recv_packet(recv_qid, type_filter, &packet);
    if (status != STATUS_SUCCESS) return status;

    status = lpc_copy_message_out(ReceiveMessage, packet.message, packet.message_size);
    if (status != STATUS_SUCCESS) return status;

    lpc_lock();
    object = lpc_get_object(PortHandle);
    if (object && object->kind == LPC_OBJECT_SERVER_COMM_PORT &&
        ((PORT_MESSAGE_NPF *)packet.message)->u2.s2.Type == LPC_REQUEST_NPF)
        object->pending_reply_msgid = ((PORT_MESSAGE_NPF *)packet.message)->MessageId;
    lpc_unlock();
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtReplyWaitReceivePortEx(
    HANDLE PortHandle, void **PortContext,
    PORT_MESSAGE_NPF *ReplyMessage, PORT_MESSAGE_NPF *ReceiveMessage,
    LARGE_INTEGER *Timeout)
{
    lpc_object_t *object;
    lpc_packet_t packet;
    NTSTATUS status;
    ULONG type_filter = 0;
    int recv_qid;
    lpc_object_kind_t kind;
    ULONG_PTR port_context = 0;

    DBG_ENTER("NTDLL", "NtReplyWaitReceivePortEx");
    DBG_ARG_HEX("PortHandle", PortHandle);
    DBG_SEP(); DBG_ARG_HEX("PortContext", PortContext);
    DBG_SEP(); DBG_ARG_HEX("ReplyMessage", ReplyMessage);
    DBG_SEP(); DBG_ARG_HEX("ReceiveMessage", ReceiveMessage);
    DBG_SEP(); DBG_ARG_HEX("Timeout", Timeout);
    DBG_END_ARGS();

    if (!ReceiveMessage) return STATUS_INVALID_PARAMETER;
    if (ReplyMessage)
    {
        status = NtReplyPort(PortHandle, ReplyMessage);
        if (status != STATUS_SUCCESS) return status;
    }

    lpc_lock();
    object = lpc_get_object(PortHandle);
    if (!object)
    {
        lpc_unlock();
        return STATUS_INVALID_HANDLE;
    }
    recv_qid = object->qid;
    kind = object->kind;
    port_context = object->port_context;
    lpc_unlock();

    if (PortContext) *PortContext = (void *)port_context;
    if (kind == LPC_OBJECT_CONNECTION_PORT) type_filter = LPC_PACKET_CONNECT_REQ;
    status = lpc_recv_packet_timeout(recv_qid, type_filter, &packet, Timeout);
    if (status != STATUS_SUCCESS) return status;

    status = lpc_copy_message_out(ReceiveMessage, packet.message, packet.message_size);
    if (status != STATUS_SUCCESS) return status;

    lpc_lock();
    object = lpc_get_object(PortHandle);
    if (object && object->kind == LPC_OBJECT_SERVER_COMM_PORT &&
        ((PORT_MESSAGE_NPF *)packet.message)->u2.s2.Type == LPC_REQUEST_NPF)
        object->pending_reply_msgid = ((PORT_MESSAGE_NPF *)packet.message)->MessageId;
    lpc_unlock();
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtReadRequestData(
    HANDLE PortHandle, PORT_MESSAGE_NPF *Message, ULONG DataEntryIndex,
    void *Buffer, ULONG BufferSize, ULONG *NumberOfBytesRead)
{
    unsigned char *src = NULL;
    ULONG available_len = 0;
    ULONG to_copy = 0;
    NTSTATUS status;

    DBG_ENTER("NTDLL", "NtReadRequestData");
    DBG_ARG_HEX("PortHandle", PortHandle);
    DBG_SEP(); DBG_ARG_HEX("Message", Message);
    DBG_SEP(); DBG_ARG_UINT("DataEntryIndex", DataEntryIndex);
    DBG_SEP(); DBG_ARG_HEX("Buffer", Buffer);
    DBG_SEP(); DBG_ARG_UINT("BufferSize", BufferSize);
    DBG_SEP(); DBG_ARG_HEX("NumberOfBytesRead", NumberOfBytesRead);
    DBG_END_ARGS();

    if (BufferSize && !Buffer) return STATUS_INVALID_PARAMETER;
    lpc_lock();
    if (!lpc_get_object(PortHandle))
    {
        lpc_unlock();
        return STATUS_INVALID_HANDLE;
    }
    lpc_unlock();

    status = lpc_message_data_span(Message, DataEntryIndex, &src, &available_len);
    if (status != STATUS_SUCCESS) return status;

    to_copy = BufferSize < available_len ? BufferSize : available_len;
    if (to_copy) memcpy(Buffer, src, to_copy);
    if (NumberOfBytesRead) *NumberOfBytesRead = to_copy;
    return (to_copy < available_len) ? STATUS_BUFFER_TOO_SMALL : STATUS_SUCCESS;
}

NTSTATUS __stdcall NtWriteRequestData(
    HANDLE PortHandle, PORT_MESSAGE_NPF *Message, ULONG DataEntryIndex,
    void *Buffer, ULONG BufferSize, ULONG *NumberOfBytesWritten)
{
    unsigned char *dst = NULL;
    ULONG available_len = 0;
    ULONG to_copy = 0;
    NTSTATUS status;

    DBG_ENTER("NTDLL", "NtWriteRequestData");
    DBG_ARG_HEX("PortHandle", PortHandle);
    DBG_SEP(); DBG_ARG_HEX("Message", Message);
    DBG_SEP(); DBG_ARG_UINT("DataEntryIndex", DataEntryIndex);
    DBG_SEP(); DBG_ARG_HEX("Buffer", Buffer);
    DBG_SEP(); DBG_ARG_UINT("BufferSize", BufferSize);
    DBG_SEP(); DBG_ARG_HEX("NumberOfBytesWritten", NumberOfBytesWritten);
    DBG_END_ARGS();

    if (BufferSize && !Buffer) return STATUS_INVALID_PARAMETER;
    lpc_lock();
    if (!lpc_get_object(PortHandle))
    {
        lpc_unlock();
        return STATUS_INVALID_HANDLE;
    }
    lpc_unlock();

    status = lpc_message_data_span(Message, DataEntryIndex, &dst, &available_len);
    if (status != STATUS_SUCCESS) return status;

    to_copy = BufferSize < available_len ? BufferSize : available_len;
    if (to_copy) memcpy(dst, Buffer, to_copy);
    if (NumberOfBytesWritten) *NumberOfBytesWritten = to_copy;
    return (BufferSize > available_len) ? STATUS_BUFFER_TOO_SMALL : STATUS_SUCCESS;
}

NTSTATUS __stdcall NtImpersonateClientOfPort(HANDLE PortHandle, PORT_MESSAGE_NPF *Message)
{
    HANDLE client_process;
    HANDLE client_thread;
    int source_token_id = -1;
    int impersonation_token_id = -1;
    int token_type = TOKEN_TYPE_PRIMARY_NPF;
    int impersonation_level = TOKEN_IMP_LEVEL_IMPERSONATION_NPF;
    int current_tid;
    NTSTATUS status = STATUS_SUCCESS;

    DBG_ENTER("NTDLL", "NtImpersonateClientOfPort");
    DBG_ARG_HEX("PortHandle", PortHandle);
    DBG_SEP(); DBG_ARG_HEX("Message", Message);
    DBG_END_ARGS();

    if (!Message) return STATUS_INVALID_PARAMETER;
    lpc_lock();
    if (!lpc_get_object(PortHandle))
    {
        lpc_unlock();
        return STATUS_INVALID_HANDLE;
    }
    lpc_unlock();

    client_process = Message->ClientId.UniqueProcess;
    client_thread = Message->ClientId.UniqueThread;
    if (!(intptr_t)client_process && !(intptr_t)client_thread) return STATUS_INVALID_PARAMETER;

    if ((intptr_t)client_thread > 0)
    {
        source_token_id = myos_token_open_thread((uint32_t)(uintptr_t)client_thread);
        if (source_token_id >= 0) myos_token_get_meta(source_token_id, &token_type, &impersonation_level);
    }
    if (source_token_id < 0 && (intptr_t)client_process > 0)
    {
        source_token_id = myos_token_open_process((uint32_t)(uintptr_t)client_process);
        if (source_token_id >= 0) myos_token_get_meta(source_token_id, &token_type, &impersonation_level);
    }
    if (source_token_id < 0) return STATUS_ACCESS_DENIED;

    if (token_type != TOKEN_TYPE_IMPERSONATION_NPF ||
        impersonation_level < TOKEN_IMP_LEVEL_IMPERSONATION_NPF)
    {
        impersonation_level = TOKEN_IMP_LEVEL_IMPERSONATION_NPF;
        impersonation_token_id = myos_token_duplicate(source_token_id, 0,
                                                      TOKEN_TYPE_IMPERSONATION_NPF,
                                                      impersonation_level);
        if (impersonation_token_id < 0)
        {
            myos_token_close(source_token_id);
            return STATUS_UNSUCCESSFUL;
        }
    }
    else
    {
        impersonation_token_id = source_token_id;
        source_token_id = -1;
    }

    current_tid = myos_thread_self();
    if (current_tid <= 0 ||
        myos_token_impersonate_thread((uint32_t)current_tid, impersonation_token_id,
                                      impersonation_level) < 0)
        status = STATUS_ACCESS_DENIED;

    if (source_token_id >= 0) myos_token_close(source_token_id);
    if (impersonation_token_id >= 0) myos_token_close(impersonation_token_id);
    return status;
}
