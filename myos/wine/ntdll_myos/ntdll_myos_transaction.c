/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
#include "ntdll_myos_helpers.h"
#include "ntdll_myos_handles.h"   /* NT handle ranges (A4) */
#include "ntdll_myos_transaction.h"
#include "dll_debug.h"

extern int snprintf(char *buf, unsigned long long size, const char *fmt, ...);
extern NTSTATUS ntdll_registry_transaction_commit(uintptr_t tx_key);
extern void ntdll_registry_transaction_rollback(uintptr_t tx_key);

#define MYOS_NT_TM_HANDLE_BASE       0x30000000
#define MYOS_NT_TX_HANDLE_BASE       0x31000000
#define MYOS_NT_RM_HANDLE_BASE       0x32000000
#define MYOS_NT_EN_HANDLE_BASE       0x33000000
#define MYOS_NT_HANDLE_STRIDE        0x01000000

#define TXMGR_OBJECT_INITIAL_SLOTS   16
#define TX_OBJECT_INITIAL_SLOTS      64
#define RM_OBJECT_INITIAL_SLOTS      32
#define EN_OBJECT_INITIAL_SLOTS      64
#define TM_HANDLE_INITIAL_SLOTS      32
#define TX_HANDLE_INITIAL_SLOTS      64
#define RM_HANDLE_INITIAL_SLOTS      64
#define EN_HANDLE_INITIAL_SLOTS      64
#define TX_SAVEPOINT_INITIAL_SLOTS   8

#define STATUS_TRANSACTION_NOT_ACTIVE      ((NTSTATUS)0xC0190003L)
#define STATUS_TRANSACTION_REQUEST_NOT_VALID ((NTSTATUS)0xC0190013L)
#define STATUS_TRANSACTION_ALREADY_ABORTED ((NTSTATUS)0xC0190015L)
#define STATUS_TRANSACTION_ALREADY_COMMITTED ((NTSTATUS)0xC0190016L)
#define STATUS_RESOURCEMANAGER_NOT_FOUND ((NTSTATUS)0xC019004FL)
#define STATUS_ENLISTMENT_NOT_FOUND ((NTSTATUS)0xC0190050L)
#define STATUS_TRANSACTIONMANAGER_NOT_FOUND ((NTSTATUS)0xC0190051L)

typedef UCHAR BOOLEAN;
typedef ULONG NOTIFICATION_MASK;

typedef struct _GUID_S
{
    ULONG Data1;
    USHORT Data2;
    USHORT Data3;
    UCHAR Data4[8];
} GUID_S;

typedef struct transaction_manager_object transaction_manager_object_t;
typedef struct transaction_object transaction_object_t;
typedef struct resource_manager_object resource_manager_object_t;
typedef struct enlistment_object enlistment_object_t;

typedef struct transaction_manager_object
{
    int used;
    char name[128];
    char log_name[260];
    int has_guid;
    GUID_S guid;
    ULONG handle_count;
} transaction_manager_object_t;

typedef struct transaction_object
{
    int used;
    char name[128];
    int has_uow;
    GUID_S uow;
    transaction_manager_object_t *tm;
    ULONG handle_count;
    ULONG external_refcount;
    ULONG state;
    ULONG savepoint_count;
    ULONG savepoint_capacity;
    ULONG *savepoints;
} transaction_object_t;

typedef struct resource_manager_object
{
    int used;
    char name[128];
    char description[128];
    int has_guid;
    GUID_S guid;
    transaction_manager_object_t *tm;
    ULONG handle_count;
} resource_manager_object_t;

typedef struct enlistment_object
{
    int used;
    char name[128];
    GUID_S guid;
    resource_manager_object_t *rm;
    transaction_object_t *tx;
    ULONG create_options;
    NOTIFICATION_MASK notification_mask;
    uintptr_t enlistment_key;
    ULONG handle_count;
} enlistment_object_t;

typedef struct transaction_manager_handle
{
    int used;
    HANDLE handle;
    int inherit;
    transaction_manager_object_t *tm;
} transaction_manager_handle_t;

typedef struct transaction_handle
{
    int used;
    HANDLE handle;
    int inherit;
    transaction_object_t *tx;
} transaction_handle_t;

typedef struct resource_manager_handle
{
    int used;
    HANDLE handle;
    int inherit;
    resource_manager_object_t *rm;
} resource_manager_handle_t;

typedef struct enlistment_handle
{
    int used;
    HANDLE handle;
    int inherit;
    enlistment_object_t *en;
} enlistment_handle_t;

enum
{
    MYOS_TX_STATE_ACTIVE = 0,
    MYOS_TX_STATE_COMMITTED = 1,
    MYOS_TX_STATE_ABORTED = 2
};

static ntdll_myos_slot_table_t g_transaction_managers;
static ntdll_myos_slot_table_t g_transactions;
static ntdll_myos_slot_table_t g_resource_managers;
static ntdll_myos_slot_table_t g_enlistments;
static ntdll_myos_slot_table_t g_tm_handles;
static ntdll_myos_slot_table_t g_tx_handles;
static ntdll_myos_slot_table_t g_rm_handles;
static ntdll_myos_slot_table_t g_en_handles;
static volatile LONG g_transaction_lock = 0;
static uintptr_t g_next_tm_handle = MYOS_NT_TM_HANDLE_BASE;
static uintptr_t g_next_tx_handle = MYOS_NT_TX_HANDLE_BASE;
static uintptr_t g_next_rm_handle = MYOS_NT_RM_HANDLE_BASE;
static uintptr_t g_next_en_handle = MYOS_NT_EN_HANDLE_BASE;
static ULONG g_next_tx_guid = 1;

static void *tx_slot_get(ntdll_myos_slot_table_t *table, int slot)
{
    if (slot < 0) return NULL;
    return ntdll_myos_slot_table_get(table, (size_t)slot);
}

static int tx_slot_ensure(ntdll_myos_slot_table_t *table, int slot,
                          size_t initial_slots, size_t elem_size)
{
    if (slot < 0) return 0;
    return ntdll_myos_slot_table_ensure(table, (size_t)slot, initial_slots, elem_size);
}

static size_t tx_slot_capacity(const ntdll_myos_slot_table_t *table)
{
    return ntdll_myos_slot_table_capacity(table);
}

static transaction_manager_object_t *tm_object_slot(int slot)
{
    return (transaction_manager_object_t *)tx_slot_get(&g_transaction_managers, slot);
}

static int tm_object_ensure(int slot)
{
    return tx_slot_ensure(&g_transaction_managers, slot, TXMGR_OBJECT_INITIAL_SLOTS,
                          sizeof(transaction_manager_object_t));
}

static transaction_object_t *tx_object_slot(int slot)
{
    return (transaction_object_t *)tx_slot_get(&g_transactions, slot);
}

static int tx_object_ensure(int slot)
{
    return tx_slot_ensure(&g_transactions, slot, TX_OBJECT_INITIAL_SLOTS,
                          sizeof(transaction_object_t));
}

static resource_manager_object_t *rm_object_slot(int slot)
{
    return (resource_manager_object_t *)tx_slot_get(&g_resource_managers, slot);
}

static int rm_object_ensure(int slot)
{
    return tx_slot_ensure(&g_resource_managers, slot, RM_OBJECT_INITIAL_SLOTS,
                          sizeof(resource_manager_object_t));
}

static enlistment_object_t *en_object_slot(int slot)
{
    return (enlistment_object_t *)tx_slot_get(&g_enlistments, slot);
}

static int en_object_ensure(int slot)
{
    return tx_slot_ensure(&g_enlistments, slot, EN_OBJECT_INITIAL_SLOTS,
                          sizeof(enlistment_object_t));
}

static transaction_manager_handle_t *tm_handle_slot(int slot)
{
    return (transaction_manager_handle_t *)tx_slot_get(&g_tm_handles, slot);
}

static int tm_handle_ensure(int slot)
{
    return tx_slot_ensure(&g_tm_handles, slot, TM_HANDLE_INITIAL_SLOTS,
                          sizeof(transaction_manager_handle_t));
}

static transaction_handle_t *tx_handle_slot(int slot)
{
    return (transaction_handle_t *)tx_slot_get(&g_tx_handles, slot);
}

static int tx_handle_ensure(int slot)
{
    return tx_slot_ensure(&g_tx_handles, slot, TX_HANDLE_INITIAL_SLOTS,
                          sizeof(transaction_handle_t));
}

static resource_manager_handle_t *rm_handle_slot(int slot)
{
    return (resource_manager_handle_t *)tx_slot_get(&g_rm_handles, slot);
}

static int rm_handle_ensure(int slot)
{
    return tx_slot_ensure(&g_rm_handles, slot, RM_HANDLE_INITIAL_SLOTS,
                          sizeof(resource_manager_handle_t));
}

static enlistment_handle_t *en_handle_slot(int slot)
{
    return (enlistment_handle_t *)tx_slot_get(&g_en_handles, slot);
}

static int en_handle_ensure(int slot)
{
    return tx_slot_ensure(&g_en_handles, slot, EN_HANDLE_INITIAL_SLOTS,
                          sizeof(enlistment_handle_t));
}

static void tx_clear_object_nolock(transaction_object_t *tx)
{
    ULONG *savepoints;
    ULONG savepoint_capacity;

    if (!tx) return;
    savepoints = tx->savepoints;
    savepoint_capacity = tx->savepoint_capacity;
    if (savepoints && savepoint_capacity)
        memset(savepoints, 0, savepoint_capacity * sizeof(*savepoints));
    memset(tx, 0, sizeof(*tx));
    tx->savepoints = savepoints;
    tx->savepoint_capacity = savepoint_capacity;
}

static int tx_handle_value_in_class(HANDLE handle, uintptr_t base)
{
    uintptr_t value = (uintptr_t)handle;
    return value >= base && value < base + MYOS_NT_HANDLE_STRIDE;
}

static int tx_handle_value_is_any_transaction_class(HANDLE handle)
{
    return tx_handle_value_in_class(handle, MYOS_NT_TM_HANDLE_BASE) ||
           tx_handle_value_in_class(handle, MYOS_NT_TX_HANDLE_BASE) ||
           tx_handle_value_in_class(handle, MYOS_NT_RM_HANDLE_BASE) ||
           tx_handle_value_in_class(handle, MYOS_NT_EN_HANDLE_BASE);
}

static int tx_ensure_savepoint_capacity(transaction_object_t *tx, ULONG needed)
{
    ULONG old_capacity, new_capacity;
    size_t bytes;
    ULONG *new_savepoints;

    if (!tx) return 0;
    if (tx->savepoint_capacity >= needed) return 1;
    old_capacity = tx->savepoint_capacity;
    new_capacity = old_capacity ? old_capacity : TX_SAVEPOINT_INITIAL_SLOTS;
    while (new_capacity < needed)
    {
        if (new_capacity > 0x40000000u) return 0;
        new_capacity *= 2;
    }
    if (ntdll_myos_size_mul_overflow(new_capacity, sizeof(*new_savepoints), &bytes))
        return 0;
    new_savepoints = (ULONG *)ntdll_myos_zalloc(bytes);
    if (!new_savepoints) return 0;
    if (tx->savepoints && old_capacity)
    {
        memcpy(new_savepoints, tx->savepoints, old_capacity * sizeof(*new_savepoints));
        myos_free(tx->savepoints);
    }
    tx->savepoints = new_savepoints;
    tx->savepoint_capacity = new_capacity;
    return 1;
}

static void transaction_lock_acquire(void)
{
    while (__sync_lock_test_and_set(&g_transaction_lock, 1)) myos_task_yield();
}

static void transaction_lock_release(void)
{
    __sync_lock_release(&g_transaction_lock);
}

static char ascii_tolower(char c)
{
    if (c >= 'A' && c <= 'Z') return (char)(c - 'A' + 'a');
    return c;
}

static int ascii_ieq(const char *a, const char *b)
{
    size_t i = 0;
    if (!a || !b) return 0;
    for (;;)
    {
        char ca = ascii_tolower(a[i]);
        char cb = ascii_tolower(b[i]);
        if (ca != cb) return 0;
        if (!ca) return 1;
        ++i;
    }
}

static void transaction_copy_name(char *dst, size_t dst_len, const char *src)
{
    size_t i = 0;
    if (!dst || !dst_len) return;
    if (!src) src = "";
    while (src[i] && i + 1 < dst_len)
    {
        dst[i] = src[i];
        ++i;
    }
    dst[i] = '\0';
}

static void transaction_extract_name(const OBJECT_ATTRIBUTES *oa, char *out, size_t out_len)
{
    char raw[256];
    char *name = raw;
    char *last = raw;

    if (!out || !out_len) return;
    out[0] = '\0';
    if (!oa || !oa->ObjectName || !oa->ObjectName->Buffer || !oa->ObjectName->Length) return;

    memset(raw, 0, sizeof(raw));
    wchar_to_char(raw, oa->ObjectName->Buffer, sizeof(raw));

    while (*name == '\\' || *name == '/') name++;
    if (!strncmp(name, "BaseNamedObjects", 16))
    {
        name += 16;
        if (*name == '\\' || *name == '/') name++;
    }

    for (char *p = name; *p; ++p)
        if ((*p == '\\' || *p == '/') && p[1]) last = p + 1;

    if (last != raw && *last) name = last;
    transaction_copy_name(out, out_len, name);
}

static void transaction_extract_unicode_name(const UNICODE_STRING *src, char *out, size_t out_len)
{
    if (!out || !out_len) return;
    out[0] = '\0';
    if (!src || !src->Buffer || !src->Length) return;
    wchar_to_char(out, src->Buffer, (int)out_len);
}

static int guid_equal(const GUID_S *a, const GUID_S *b)
{
    if (!a || !b) return 0;
    if (a->Data1 != b->Data1 || a->Data2 != b->Data2 || a->Data3 != b->Data3) return 0;
    for (int i = 0; i < 8; ++i) if (a->Data4[i] != b->Data4[i]) return 0;
    return 1;
}

static void guid_generate(GUID_S *guid)
{
    ULONG seed = g_next_tx_guid++;
    if (!guid) return;
    memset(guid, 0, sizeof(*guid));
    guid->Data1 = seed;
    guid->Data2 = 0x4d59;
    guid->Data3 = 0x4f53;
    guid->Data4[0] = 'T';
    guid->Data4[1] = 'X';
    guid->Data4[2] = (UCHAR)(seed >> 24);
    guid->Data4[3] = (UCHAR)(seed >> 16);
    guid->Data4[4] = (UCHAR)(seed >> 8);
    guid->Data4[5] = (UCHAR)seed;
    guid->Data4[6] = 0xaa;
    guid->Data4[7] = 0x55;
}

static transaction_manager_handle_t *tm_find_handle_nolock(HANDLE handle)
{
    handle = (HANDLE)myos_nth_canon(handle);   /* tag bits */
    for (size_t i = 0; i < tx_slot_capacity(&g_tm_handles); ++i)
    {
        transaction_manager_handle_t *entry = tm_handle_slot((int)i);
        if (entry && entry->used && entry->handle == handle)
            return entry;
    }
    return NULL;
}

static transaction_handle_t *tx_find_handle_nolock(HANDLE handle)
{
    handle = (HANDLE)myos_nth_canon(handle);   /* tag bits */
    for (size_t i = 0; i < tx_slot_capacity(&g_tx_handles); ++i)
    {
        transaction_handle_t *entry = tx_handle_slot((int)i);
        if (entry && entry->used && entry->handle == handle)
            return entry;
    }
    return NULL;
}

static resource_manager_handle_t *rm_find_handle_nolock(HANDLE handle)
{
    handle = (HANDLE)myos_nth_canon(handle);   /* tag bits */
    for (size_t i = 0; i < tx_slot_capacity(&g_rm_handles); ++i)
    {
        resource_manager_handle_t *entry = rm_handle_slot((int)i);
        if (entry && entry->used && entry->handle == handle)
            return entry;
    }
    return NULL;
}

static enlistment_handle_t *en_find_handle_nolock(HANDLE handle)
{
    handle = (HANDLE)myos_nth_canon(handle);   /* tag bits */
    for (size_t i = 0; i < tx_slot_capacity(&g_en_handles); ++i)
    {
        enlistment_handle_t *entry = en_handle_slot((int)i);
        if (entry && entry->used && entry->handle == handle)
            return entry;
    }
    return NULL;
}

static transaction_manager_object_t *tm_alloc_object_nolock(void)
{
    for (int i = 0;; ++i)
    {
        transaction_manager_object_t *tm = tm_object_slot(i);
        if (!tm)
        {
            if (!tm_object_ensure(i)) return NULL;
            tm = tm_object_slot(i);
            if (!tm) return NULL;
        }
        if (!tm->used)
        {
            memset(tm, 0, sizeof(*tm));
            tm->used = 1;
            return tm;
        }
    }
}

static transaction_object_t *tx_alloc_object_nolock(void)
{
    for (int i = 0;; ++i)
    {
        transaction_object_t *tx = tx_object_slot(i);
        if (!tx)
        {
            if (!tx_object_ensure(i)) return NULL;
            tx = tx_object_slot(i);
            if (!tx) return NULL;
        }
        if (!tx->used)
        {
            tx_clear_object_nolock(tx);
            tx->used = 1;
            tx->state = MYOS_TX_STATE_ACTIVE;
            return tx;
        }
    }
}

static resource_manager_object_t *rm_alloc_object_nolock(void)
{
    for (int i = 0;; ++i)
    {
        resource_manager_object_t *rm = rm_object_slot(i);
        if (!rm)
        {
            if (!rm_object_ensure(i)) return NULL;
            rm = rm_object_slot(i);
            if (!rm) return NULL;
        }
        if (!rm->used)
        {
            memset(rm, 0, sizeof(*rm));
            rm->used = 1;
            return rm;
        }
    }
}

static enlistment_object_t *en_alloc_object_nolock(void)
{
    for (int i = 0;; ++i)
    {
        enlistment_object_t *en = en_object_slot(i);
        if (!en)
        {
            if (!en_object_ensure(i)) return NULL;
            en = en_object_slot(i);
            if (!en) return NULL;
        }
        if (!en->used)
        {
            memset(en, 0, sizeof(*en));
            en->used = 1;
            return en;
        }
    }
}

static NTSTATUS tm_alloc_handle_nolock(transaction_manager_object_t *tm, int inherit, HANDLE *handle_out)
{
    if (!tm || !handle_out) return STATUS_INVALID_PARAMETER;
    for (int i = 0;; ++i)
    {
        transaction_manager_handle_t *entry = tm_handle_slot(i);
        if (!entry)
        {
            if (!tm_handle_ensure(i)) return STATUS_INSUFFICIENT_RESOURCES;
            entry = tm_handle_slot(i);
            if (!entry) return STATUS_INSUFFICIENT_RESOURCES;
        }
        if (!entry->used)
        {
            HANDLE handle = (HANDLE)myos_nth_take(&g_next_tm_handle);
            entry->used = 1;
            entry->handle = handle;
            entry->inherit = inherit ? 1 : 0;
            entry->tm = tm;
            tm->handle_count++;
            *handle_out = handle;
            return STATUS_SUCCESS;
        }
    }
}

static NTSTATUS tx_alloc_handle_nolock(transaction_object_t *tx, int inherit, HANDLE *handle_out)
{
    if (!tx || !handle_out) return STATUS_INVALID_PARAMETER;
    for (int i = 0;; ++i)
    {
        transaction_handle_t *entry = tx_handle_slot(i);
        if (!entry)
        {
            if (!tx_handle_ensure(i)) return STATUS_INSUFFICIENT_RESOURCES;
            entry = tx_handle_slot(i);
            if (!entry) return STATUS_INSUFFICIENT_RESOURCES;
        }
        if (!entry->used)
        {
            HANDLE handle = (HANDLE)myos_nth_take(&g_next_tx_handle);
            entry->used = 1;
            entry->handle = handle;
            entry->inherit = inherit ? 1 : 0;
            entry->tx = tx;
            tx->handle_count++;
            *handle_out = handle;
            return STATUS_SUCCESS;
        }
    }
}

static NTSTATUS rm_alloc_handle_nolock(resource_manager_object_t *rm, int inherit, HANDLE *handle_out)
{
    if (!rm || !handle_out) return STATUS_INVALID_PARAMETER;
    for (int i = 0;; ++i)
    {
        resource_manager_handle_t *entry = rm_handle_slot(i);
        if (!entry)
        {
            if (!rm_handle_ensure(i)) return STATUS_INSUFFICIENT_RESOURCES;
            entry = rm_handle_slot(i);
            if (!entry) return STATUS_INSUFFICIENT_RESOURCES;
        }
        if (!entry->used)
        {
            HANDLE handle = (HANDLE)myos_nth_take(&g_next_rm_handle);
            entry->used = 1;
            entry->handle = handle;
            entry->inherit = inherit ? 1 : 0;
            entry->rm = rm;
            rm->handle_count++;
            *handle_out = handle;
            return STATUS_SUCCESS;
        }
    }
}

static NTSTATUS en_alloc_handle_nolock(enlistment_object_t *en, int inherit, HANDLE *handle_out)
{
    if (!en || !handle_out) return STATUS_INVALID_PARAMETER;
    for (int i = 0;; ++i)
    {
        enlistment_handle_t *entry = en_handle_slot(i);
        if (!entry)
        {
            if (!en_handle_ensure(i)) return STATUS_INSUFFICIENT_RESOURCES;
            entry = en_handle_slot(i);
            if (!entry) return STATUS_INSUFFICIENT_RESOURCES;
        }
        if (!entry->used)
        {
            HANDLE handle = (HANDLE)myos_nth_take(&g_next_en_handle);
            entry->used = 1;
            entry->handle = handle;
            entry->inherit = inherit ? 1 : 0;
            entry->en = en;
            en->handle_count++;
            *handle_out = handle;
            return STATUS_SUCCESS;
        }
    }
}

static int tm_refcount_from_transactions_nolock(transaction_manager_object_t *tm)
{
    int refs = 0;
    if (!tm) return 0;
    for (size_t i = 0; i < tx_slot_capacity(&g_transactions); ++i)
    {
        transaction_object_t *tx = tx_object_slot((int)i);
        if (tx && tx->used && tx->tm == tm)
            ++refs;
    }
    return refs;
}

static int tm_refcount_from_resource_managers_nolock(transaction_manager_object_t *tm)
{
    int refs = 0;
    if (!tm) return 0;
    for (size_t i = 0; i < tx_slot_capacity(&g_resource_managers); ++i)
    {
        resource_manager_object_t *rm = rm_object_slot((int)i);
        if (rm && rm->used && rm->tm == tm)
            ++refs;
    }
    return refs;
}

static int tx_refcount_from_enlistments_nolock(transaction_object_t *tx)
{
    int refs = 0;
    if (!tx) return 0;
    for (size_t i = 0; i < tx_slot_capacity(&g_enlistments); ++i)
    {
        enlistment_object_t *en = en_object_slot((int)i);
        if (en && en->used && en->tx == tx)
            ++refs;
    }
    return refs;
}

static int rm_refcount_from_enlistments_nolock(resource_manager_object_t *rm)
{
    int refs = 0;
    if (!rm) return 0;
    for (size_t i = 0; i < tx_slot_capacity(&g_enlistments); ++i)
    {
        enlistment_object_t *en = en_object_slot((int)i);
        if (en && en->used && en->rm == rm)
            ++refs;
    }
    return refs;
}

static void tm_try_destroy_nolock(transaction_manager_object_t *tm)
{
    if (!tm || !tm->used) return;
    if (tm->handle_count != 0) return;
    if (tm_refcount_from_transactions_nolock(tm) != 0) return;
    if (tm_refcount_from_resource_managers_nolock(tm) != 0) return;
    memset(tm, 0, sizeof(*tm));
}

static void tx_try_destroy_nolock(transaction_object_t *tx)
{
    if (!tx || !tx->used) return;
    if (tx->handle_count != 0) return;
    if (tx->external_refcount != 0) return;
    if (tx_refcount_from_enlistments_nolock(tx) != 0) return;
    tx_clear_object_nolock(tx);
}

static void rm_try_destroy_nolock(resource_manager_object_t *rm)
{
    if (!rm || !rm->used) return;
    if (rm->handle_count != 0) return;
    if (rm_refcount_from_enlistments_nolock(rm) != 0) return;
    memset(rm, 0, sizeof(*rm));
}

static void en_try_destroy_nolock(enlistment_object_t *en)
{
    if (!en || !en->used) return;
    if (en->handle_count != 0) return;
    memset(en, 0, sizeof(*en));
}

static transaction_manager_object_t *tm_find_named_nolock(const char *name)
{
    if (!name || !name[0]) return NULL;
    for (size_t i = 0; i < tx_slot_capacity(&g_transaction_managers); ++i)
    {
        transaction_manager_object_t *tm = tm_object_slot((int)i);
        if (tm && tm->used && ascii_ieq(tm->name, name))
            return tm;
    }
    return NULL;
}

static transaction_manager_object_t *tm_find_log_nolock(const char *log_name)
{
    if (!log_name || !log_name[0]) return NULL;
    for (size_t i = 0; i < tx_slot_capacity(&g_transaction_managers); ++i)
    {
        transaction_manager_object_t *tm = tm_object_slot((int)i);
        if (tm && tm->used && ascii_ieq(tm->log_name, log_name))
            return tm;
    }
    return NULL;
}

static transaction_manager_object_t *tm_find_guid_nolock(const GUID_S *guid)
{
    if (!guid) return NULL;
    for (size_t i = 0; i < tx_slot_capacity(&g_transaction_managers); ++i)
    {
        transaction_manager_object_t *tm = tm_object_slot((int)i);
        if (tm && tm->used && tm->has_guid && guid_equal(&tm->guid, guid))
            return tm;
    }
    return NULL;
}

static transaction_object_t *tx_find_named_nolock(const char *name)
{
    if (!name || !name[0]) return NULL;
    for (size_t i = 0; i < tx_slot_capacity(&g_transactions); ++i)
    {
        transaction_object_t *tx = tx_object_slot((int)i);
        if (tx && tx->used && ascii_ieq(tx->name, name))
            return tx;
    }
    return NULL;
}

static transaction_object_t *tx_find_uow_nolock(const GUID_S *uow)
{
    if (!uow) return NULL;
    for (size_t i = 0; i < tx_slot_capacity(&g_transactions); ++i)
    {
        transaction_object_t *tx = tx_object_slot((int)i);
        if (tx && tx->used && tx->has_uow && guid_equal(&tx->uow, uow))
            return tx;
    }
    return NULL;
}

static resource_manager_object_t *rm_find_named_nolock(const char *name)
{
    if (!name || !name[0]) return NULL;
    for (size_t i = 0; i < tx_slot_capacity(&g_resource_managers); ++i)
    {
        resource_manager_object_t *rm = rm_object_slot((int)i);
        if (rm && rm->used && ascii_ieq(rm->name, name))
            return rm;
    }
    return NULL;
}

static resource_manager_object_t *rm_find_guid_nolock(const GUID_S *guid)
{
    if (!guid) return NULL;
    for (size_t i = 0; i < tx_slot_capacity(&g_resource_managers); ++i)
    {
        resource_manager_object_t *rm = rm_object_slot((int)i);
        if (rm && rm->used && rm->has_guid && guid_equal(&rm->guid, guid))
            return rm;
    }
    return NULL;
}

static enlistment_object_t *en_find_named_nolock(const char *name)
{
    if (!name || !name[0]) return NULL;
    for (size_t i = 0; i < tx_slot_capacity(&g_enlistments); ++i)
    {
        enlistment_object_t *en = en_object_slot((int)i);
        if (en && en->used && ascii_ieq(en->name, name))
            return en;
    }
    return NULL;
}

static enlistment_object_t *en_find_guid_nolock(const GUID_S *guid)
{
    if (!guid) return NULL;
    for (size_t i = 0; i < tx_slot_capacity(&g_enlistments); ++i)
    {
        enlistment_object_t *en = en_object_slot((int)i);
        if (en && en->used && guid_equal(&en->guid, guid))
            return en;
    }
    return NULL;
}

static transaction_object_t *tx_from_key_nolock(uintptr_t tx_key)
{
    for (size_t i = 0; i < tx_slot_capacity(&g_transactions); ++i)
    {
        transaction_object_t *tx = tx_object_slot((int)i);
        if (tx && tx->used && (uintptr_t)tx == tx_key)
            return tx;
    }
    return NULL;
}

static NTSTATUS tm_resolve_handle_nolock(HANDLE handle, transaction_manager_object_t **tm_out)
{
    transaction_manager_handle_t *entry = tm_find_handle_nolock(handle);
    if (!entry || !entry->tm) return STATUS_INVALID_HANDLE;
    if (tm_out) *tm_out = entry->tm;
    return STATUS_SUCCESS;
}

static NTSTATUS tx_resolve_handle_nolock(HANDLE handle, transaction_object_t **tx_out)
{
    transaction_handle_t *entry = tx_find_handle_nolock(handle);
    if (!entry || !entry->tx) return STATUS_INVALID_HANDLE;
    if (tx_out) *tx_out = entry->tx;
    return STATUS_SUCCESS;
}

static NTSTATUS rm_resolve_handle_nolock(HANDLE handle, resource_manager_object_t **rm_out)
{
    resource_manager_handle_t *entry = rm_find_handle_nolock(handle);
    if (!entry || !entry->rm) return STATUS_INVALID_HANDLE;
    if (rm_out) *rm_out = entry->rm;
    return STATUS_SUCCESS;
}

static NTSTATUS en_resolve_handle_nolock(HANDLE handle, enlistment_object_t **en_out)
{
    enlistment_handle_t *entry = en_find_handle_nolock(handle);
    if (!entry || !entry->en) return STATUS_INVALID_HANDLE;
    if (en_out) *en_out = entry->en;
    return STATUS_SUCCESS;
}

int ntdll_transaction_handle_in_range(HANDLE handle)
{
    int found;

    if (!tx_handle_value_is_any_transaction_class(handle))
        return 0;
    transaction_lock_acquire();
    found = (tm_find_handle_nolock(handle) != NULL) ||
            (tx_find_handle_nolock(handle) != NULL) ||
            (rm_find_handle_nolock(handle) != NULL) ||
            (en_find_handle_nolock(handle) != NULL);
    transaction_lock_release();
    return found;
}

int ntdll_transaction_is_handle(HANDLE handle)
{
    int found = 0;
    transaction_lock_acquire();
    found = (tm_find_handle_nolock(handle) != NULL) ||
            (tx_find_handle_nolock(handle) != NULL) ||
            (rm_find_handle_nolock(handle) != NULL) ||
            (en_find_handle_nolock(handle) != NULL);
    transaction_lock_release();
    return found;
}

const WCHAR *ntdll_transaction_get_type_name(HANDLE handle)
{
    uintptr_t value = (uintptr_t)handle;
    if (value >= MYOS_NT_TM_HANDLE_BASE && value < MYOS_NT_TM_HANDLE_BASE + MYOS_NT_HANDLE_STRIDE)
        return L"TransactionManager";
    if (value >= MYOS_NT_TX_HANDLE_BASE && value < MYOS_NT_TX_HANDLE_BASE + MYOS_NT_HANDLE_STRIDE)
        return L"Transaction";
    if (value >= MYOS_NT_RM_HANDLE_BASE && value < MYOS_NT_RM_HANDLE_BASE + MYOS_NT_HANDLE_STRIDE)
        return L"ResourceManager";
    if (value >= MYOS_NT_EN_HANDLE_BASE && value < MYOS_NT_EN_HANDLE_BASE + MYOS_NT_HANDLE_STRIDE)
        return L"Enlistment";
    return NULL;
}

NTSTATUS ntdll_transaction_close_handle(HANDLE handle)
{
    transaction_manager_handle_t *tm_entry;
    transaction_handle_t *tx_entry;
    resource_manager_handle_t *rm_entry;
    enlistment_handle_t *en_entry;

    transaction_lock_acquire();
    tm_entry = tm_find_handle_nolock(handle);
    if (tm_entry)
    {
        transaction_manager_object_t *tm = tm_entry->tm;
        memset(tm_entry, 0, sizeof(*tm_entry));
        if (tm && tm->handle_count) tm->handle_count--;
        tm_try_destroy_nolock(tm);
        transaction_lock_release();
        return STATUS_SUCCESS;
    }

    tx_entry = tx_find_handle_nolock(handle);
    if (tx_entry)
    {
        int auto_abort = 0;
        uintptr_t tx_key = 0;
        transaction_object_t *tx = tx_entry->tx;
        transaction_manager_object_t *tm = tx ? tx->tm : NULL;
        memset(tx_entry, 0, sizeof(*tx_entry));
        if (tx && tx->handle_count) tx->handle_count--;
        if (tx && tx->handle_count == 0 && tx->external_refcount > 0 && tx->state == MYOS_TX_STATE_ACTIVE)
        {
            tx->state = MYOS_TX_STATE_ABORTED;
            tx->external_refcount++;
            tx_key = (uintptr_t)tx;
            auto_abort = 1;
        }
        tx_try_destroy_nolock(tx);
        tm_try_destroy_nolock(tm);
        transaction_lock_release();
        if (auto_abort)
        {
            ntdll_registry_transaction_rollback(tx_key);
            ntdll_transaction_release_external_ref(tx_key);
        }
        return STATUS_SUCCESS;
    }

    rm_entry = rm_find_handle_nolock(handle);
    if (rm_entry)
    {
        resource_manager_object_t *rm = rm_entry->rm;
        transaction_manager_object_t *tm = rm ? rm->tm : NULL;
        memset(rm_entry, 0, sizeof(*rm_entry));
        if (rm && rm->handle_count) rm->handle_count--;
        rm_try_destroy_nolock(rm);
        tm_try_destroy_nolock(tm);
        transaction_lock_release();
        return STATUS_SUCCESS;
    }

    en_entry = en_find_handle_nolock(handle);
    if (en_entry)
    {
        enlistment_object_t *en = en_entry->en;
        resource_manager_object_t *rm = en ? en->rm : NULL;
        transaction_object_t *tx = en ? en->tx : NULL;
        transaction_manager_object_t *tm = rm ? rm->tm : (tx ? tx->tm : NULL);
        memset(en_entry, 0, sizeof(*en_entry));
        if (en && en->handle_count) en->handle_count--;
        en_try_destroy_nolock(en);
        rm_try_destroy_nolock(rm);
        tx_try_destroy_nolock(tx);
        tm_try_destroy_nolock(tm);
        transaction_lock_release();
        return STATUS_SUCCESS;
    }
    transaction_lock_release();
    return STATUS_INVALID_HANDLE;
}

NTSTATUS ntdll_transaction_duplicate_handle(HANDLE source, HANDLE *dest)
{
    transaction_manager_handle_t *tm_entry;
    transaction_handle_t *tx_entry;
    resource_manager_handle_t *rm_entry;
    enlistment_handle_t *en_entry;
    NTSTATUS status;

    if (!dest) return STATUS_INVALID_PARAMETER;
    *dest = NULL;

    transaction_lock_acquire();
    tm_entry = tm_find_handle_nolock(source);
    if (tm_entry)
    {
        status = tm_alloc_handle_nolock(tm_entry->tm, tm_entry->inherit, dest);
        transaction_lock_release();
        return status;
    }

    tx_entry = tx_find_handle_nolock(source);
    if (tx_entry)
    {
        status = tx_alloc_handle_nolock(tx_entry->tx, tx_entry->inherit, dest);
        transaction_lock_release();
        return status;
    }

    rm_entry = rm_find_handle_nolock(source);
    if (rm_entry)
    {
        status = rm_alloc_handle_nolock(rm_entry->rm, rm_entry->inherit, dest);
        transaction_lock_release();
        return status;
    }

    en_entry = en_find_handle_nolock(source);
    if (en_entry)
    {
        status = en_alloc_handle_nolock(en_entry->en, en_entry->inherit, dest);
        transaction_lock_release();
        return status;
    }
    transaction_lock_release();
    return STATUS_INVALID_HANDLE;
}

int ntdll_transaction_get_handle_inherit(HANDLE handle, int *inherit_out)
{
    int ret = -1;
    transaction_manager_handle_t *tm_entry;
    transaction_handle_t *tx_entry;
    resource_manager_handle_t *rm_entry;
    enlistment_handle_t *en_entry;

    transaction_lock_acquire();
    tm_entry = tm_find_handle_nolock(handle);
    tx_entry = tm_entry ? NULL : tx_find_handle_nolock(handle);
    rm_entry = (tm_entry || tx_entry) ? NULL : rm_find_handle_nolock(handle);
    en_entry = (tm_entry || tx_entry || rm_entry) ? NULL : en_find_handle_nolock(handle);
    if (tm_entry) { if (inherit_out) *inherit_out = tm_entry->inherit; ret = 0; }
    else if (tx_entry) { if (inherit_out) *inherit_out = tx_entry->inherit; ret = 0; }
    else if (rm_entry) { if (inherit_out) *inherit_out = rm_entry->inherit; ret = 0; }
    else if (en_entry) { if (inherit_out) *inherit_out = en_entry->inherit; ret = 0; }
    transaction_lock_release();
    return ret;
}

NTSTATUS ntdll_transaction_set_handle_inherit(HANDLE handle, int inherit)
{
    transaction_manager_handle_t *tm_entry;
    transaction_handle_t *tx_entry;
    resource_manager_handle_t *rm_entry;
    enlistment_handle_t *en_entry;

    transaction_lock_acquire();
    tm_entry = tm_find_handle_nolock(handle);
    tx_entry = tm_entry ? NULL : tx_find_handle_nolock(handle);
    rm_entry = (tm_entry || tx_entry) ? NULL : rm_find_handle_nolock(handle);
    en_entry = (tm_entry || tx_entry || rm_entry) ? NULL : en_find_handle_nolock(handle);
    if (tm_entry) tm_entry->inherit = inherit ? 1 : 0;
    else if (tx_entry) tx_entry->inherit = inherit ? 1 : 0;
    else if (rm_entry) rm_entry->inherit = inherit ? 1 : 0;
    else if (en_entry) en_entry->inherit = inherit ? 1 : 0;
    else
    {
        transaction_lock_release();
        return STATUS_INVALID_HANDLE;
    }
    transaction_lock_release();
    return STATUS_SUCCESS;
}

int ntdll_transaction_get_nt_name(HANDLE handle, WCHAR *buffer, ULONG buffer_chars)
{
    int ret = -1;
    char nt_name[180];
    transaction_manager_handle_t *tm_entry;
    transaction_handle_t *tx_entry;
    resource_manager_handle_t *rm_entry;
    enlistment_handle_t *en_entry;

    transaction_lock_acquire();
    tm_entry = tm_find_handle_nolock(handle);
    tx_entry = tm_entry ? NULL : tx_find_handle_nolock(handle);
    rm_entry = (tm_entry || tx_entry) ? NULL : rm_find_handle_nolock(handle);
    en_entry = (tm_entry || tx_entry || rm_entry) ? NULL : en_find_handle_nolock(handle);
    if (tm_entry && tm_entry->tm && tm_entry->tm->name[0])
        snprintf(nt_name, sizeof(nt_name), "\\BaseNamedObjects\\%s", tm_entry->tm->name);
    else if (tx_entry && tx_entry->tx && tx_entry->tx->name[0])
        snprintf(nt_name, sizeof(nt_name), "\\BaseNamedObjects\\%s", tx_entry->tx->name);
    else if (rm_entry && rm_entry->rm && rm_entry->rm->name[0])
        snprintf(nt_name, sizeof(nt_name), "\\BaseNamedObjects\\%s", rm_entry->rm->name);
    else if (en_entry && en_entry->en && en_entry->en->name[0])
        snprintf(nt_name, sizeof(nt_name), "\\BaseNamedObjects\\%s", en_entry->en->name);
    else nt_name[0] = '\0';
    if (tm_entry || tx_entry || rm_entry || en_entry)
    {
        if (buffer && buffer_chars) char_to_wchar(buffer, nt_name, (int)buffer_chars);
        ret = 0;
    }
    transaction_lock_release();
    return ret;
}

ULONG ntdll_transaction_get_handle_count(HANDLE handle)
{
    ULONG count = 0;
    transaction_manager_handle_t *tm_entry;
    transaction_handle_t *tx_entry;
    resource_manager_handle_t *rm_entry;
    enlistment_handle_t *en_entry;

    transaction_lock_acquire();
    tm_entry = tm_find_handle_nolock(handle);
    tx_entry = tm_entry ? NULL : tx_find_handle_nolock(handle);
    rm_entry = (tm_entry || tx_entry) ? NULL : rm_find_handle_nolock(handle);
    en_entry = (tm_entry || tx_entry || rm_entry) ? NULL : en_find_handle_nolock(handle);
    if (tm_entry && tm_entry->tm) count = tm_entry->tm->handle_count;
    else if (tx_entry && tx_entry->tx) count = tx_entry->tx->handle_count;
    else if (rm_entry && rm_entry->rm) count = rm_entry->rm->handle_count;
    else if (en_entry && en_entry->en) count = en_entry->en->handle_count;
    transaction_lock_release();
    return count;
}

NTSTATUS ntdll_transaction_make_temporary(HANDLE handle)
{
    transaction_manager_handle_t *tm_entry;
    transaction_handle_t *tx_entry;
    resource_manager_handle_t *rm_entry;
    enlistment_handle_t *en_entry;

    transaction_lock_acquire();
    tm_entry = tm_find_handle_nolock(handle);
    tx_entry = tm_entry ? NULL : tx_find_handle_nolock(handle);
    rm_entry = (tm_entry || tx_entry) ? NULL : rm_find_handle_nolock(handle);
    en_entry = (tm_entry || tx_entry || rm_entry) ? NULL : en_find_handle_nolock(handle);
    if (tm_entry && tm_entry->tm) tm_entry->tm->name[0] = '\0';
    else if (tx_entry && tx_entry->tx) tx_entry->tx->name[0] = '\0';
    else if (rm_entry && rm_entry->rm) rm_entry->rm->name[0] = '\0';
    else if (en_entry && en_entry->en) en_entry->en->name[0] = '\0';
    else
    {
        transaction_lock_release();
        return STATUS_INVALID_HANDLE;
    }
    transaction_lock_release();
    return STATUS_SUCCESS;
}

uintptr_t ntdll_transaction_get_key(HANDLE transaction_handle)
{
    uintptr_t key = 0;
    transaction_object_t *tx = NULL;

    transaction_lock_acquire();
    if (NT_SUCCESS(tx_resolve_handle_nolock(transaction_handle, &tx)) && tx)
        key = (uintptr_t)tx;
    transaction_lock_release();
    return key;
}

NTSTATUS ntdll_transaction_add_external_ref(HANDLE transaction_handle, uintptr_t *tx_key_out)
{
    transaction_object_t *tx = NULL;
    NTSTATUS status;

    if (tx_key_out) *tx_key_out = 0;
    transaction_lock_acquire();
    if (tx_handle_value_is_any_transaction_class(transaction_handle) &&
        !tx_handle_value_in_class(transaction_handle, MYOS_NT_TX_HANDLE_BASE))
    {
        transaction_lock_release();
        return STATUS_OBJECT_TYPE_MISMATCH;
    }
    status = tx_resolve_handle_nolock(transaction_handle, &tx);
    if (!NT_SUCCESS(status) || !tx)
    {
        transaction_lock_release();
        return status;
    }
    tx->external_refcount++;
    if (tx_key_out) *tx_key_out = (uintptr_t)tx;
    transaction_lock_release();
    return STATUS_SUCCESS;
}

NTSTATUS ntdll_transaction_release_external_ref(uintptr_t tx_key)
{
    transaction_object_t *tx;
    transaction_manager_object_t *tm;

    transaction_lock_acquire();
    tx = tx_from_key_nolock(tx_key);
    if (!tx)
    {
        transaction_lock_release();
        return STATUS_INVALID_HANDLE;
    }
    tm = tx->tm;
    if (tx->external_refcount) tx->external_refcount--;
    tx_try_destroy_nolock(tx);
    tm_try_destroy_nolock(tm);
    transaction_lock_release();
    return STATUS_SUCCESS;
}

NTSTATUS ntdll_transaction_require_active(HANDLE transaction_handle)
{
    transaction_object_t *tx = NULL;
    NTSTATUS status;

    transaction_lock_acquire();
    if (tx_handle_value_is_any_transaction_class(transaction_handle) &&
        !tx_handle_value_in_class(transaction_handle, MYOS_NT_TX_HANDLE_BASE))
    {
        transaction_lock_release();
        return STATUS_OBJECT_TYPE_MISMATCH;
    }
    status = tx_resolve_handle_nolock(transaction_handle, &tx);
    if (!NT_SUCCESS(status))
    {
        transaction_lock_release();
        return status;
    }
    if (tx->state == MYOS_TX_STATE_COMMITTED)
    {
        transaction_lock_release();
        return STATUS_TRANSACTION_ALREADY_COMMITTED;
    }
    if (tx->state == MYOS_TX_STATE_ABORTED)
    {
        transaction_lock_release();
        return STATUS_TRANSACTION_ALREADY_ABORTED;
    }
    transaction_lock_release();
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtCreateTransactionManager(HANDLE *TmHandle, ACCESS_MASK DesiredAccess,
                                              OBJECT_ATTRIBUTES *ObjectAttributes,
                                              UNICODE_STRING *LogFileName,
                                              ULONG CreateOptions,
                                              ULONG CommitStrength)
{
    char name[128];
    char log_name[260];
    transaction_manager_object_t *tm;
    NTSTATUS status;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtCreateTransactionManager");
    DBG_ARG_HEX("TmHandle", TmHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_HEX("LogFileName", LogFileName);
    DBG_SEP(); DBG_ARG_UINT("CreateOptions", CreateOptions);
    DBG_SEP(); DBG_ARG_UINT("CommitStrength", CommitStrength);
    DBG_END_ARGS();
    (void)DesiredAccess;
    (void)CreateOptions;
    (void)CommitStrength;

    if (!TmHandle) return STATUS_INVALID_PARAMETER;
    *TmHandle = NULL;
    transaction_extract_name(ObjectAttributes, name, sizeof(name));
    transaction_extract_unicode_name(LogFileName, log_name, sizeof(log_name));

    transaction_lock_acquire();
    tm = name[0] ? tm_find_named_nolock(name) : NULL;
    if (!tm && log_name[0]) tm = tm_find_log_nolock(log_name);
    if (tm)
    {
        status = tm_alloc_handle_nolock(tm,
                                        (ObjectAttributes && (ObjectAttributes->Attributes & OBJ_INHERIT)) ? 1 : 0,
                                        TmHandle);
        transaction_lock_release();
        return NT_SUCCESS(status) ? STATUS_OBJECT_NAME_EXISTS : status;
    }

    tm = tm_alloc_object_nolock();
    if (!tm)
    {
        transaction_lock_release();
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    transaction_copy_name(tm->name, sizeof(tm->name), name);
    transaction_copy_name(tm->log_name, sizeof(tm->log_name), log_name);
    status = tm_alloc_handle_nolock(tm,
                                    (ObjectAttributes && (ObjectAttributes->Attributes & OBJ_INHERIT)) ? 1 : 0,
                                    TmHandle);
    if (!NT_SUCCESS(status)) memset(tm, 0, sizeof(*tm));
    transaction_lock_release();
    return status;
}

NTSTATUS __stdcall NtOpenTransactionManager(HANDLE *TmHandle, ACCESS_MASK DesiredAccess,
                                            OBJECT_ATTRIBUTES *ObjectAttributes,
                                            GUID_S *TmIdentity,
                                            ULONG OpenOptions,
                                            UNICODE_STRING *LogFileName)
{
    char name[128];
    char log_name[260];
    int selector_count = 0;
    transaction_manager_object_t *tm = NULL;
    NTSTATUS status;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtOpenTransactionManager");
    DBG_ARG_HEX("TmHandle", TmHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_HEX("TmIdentity", TmIdentity);
    DBG_SEP(); DBG_ARG_UINT("OpenOptions", OpenOptions);
    DBG_SEP(); DBG_ARG_HEX("LogFileName", LogFileName);
    DBG_END_ARGS();
    (void)DesiredAccess;
    (void)OpenOptions;

    if (!TmHandle) return STATUS_INVALID_PARAMETER;
    *TmHandle = NULL;

    transaction_extract_name(ObjectAttributes, name, sizeof(name));
    transaction_extract_unicode_name(LogFileName, log_name, sizeof(log_name));
    if (name[0]) ++selector_count;
    if (log_name[0]) ++selector_count;
    if (TmIdentity) ++selector_count;
    if (selector_count != 1) return STATUS_INVALID_PARAMETER;

    transaction_lock_acquire();
    if (name[0]) tm = tm_find_named_nolock(name);
    else if (log_name[0]) tm = tm_find_log_nolock(log_name);
    else tm = tm_find_guid_nolock(TmIdentity);

    if (!tm)
    {
        transaction_lock_release();
        return STATUS_TRANSACTIONMANAGER_NOT_FOUND;
    }

    status = tm_alloc_handle_nolock(tm,
                                    (ObjectAttributes && (ObjectAttributes->Attributes & OBJ_INHERIT)) ? 1 : 0,
                                    TmHandle);
    transaction_lock_release();
    return status;
}

NTSTATUS __stdcall NtCreateTransaction(HANDLE *TransactionHandle, ACCESS_MASK DesiredAccess,
                                       OBJECT_ATTRIBUTES *ObjectAttributes, GUID_S *Uow,
                                       HANDLE TmHandle, ULONG CreateOptions,
                                       ULONG IsolationLevel, ULONG IsolationFlags,
                                       LARGE_INTEGER *Timeout, UNICODE_STRING *Description)
{
    char name[128];
    transaction_manager_object_t *tm = NULL;
    transaction_object_t *tx = NULL;
    NTSTATUS status;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtCreateTransaction");
    DBG_ARG_HEX("TransactionHandle", TransactionHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_HEX("Uow", Uow);
    DBG_SEP(); DBG_ARG_HEX("TmHandle", TmHandle);
    DBG_SEP(); DBG_ARG_UINT("CreateOptions", CreateOptions);
    DBG_SEP(); DBG_ARG_UINT("IsolationLevel", IsolationLevel);
    DBG_SEP(); DBG_ARG_UINT("IsolationFlags", IsolationFlags);
    DBG_SEP(); DBG_ARG_HEX("Timeout", Timeout);
    DBG_SEP(); DBG_ARG_HEX("Description", Description);
    DBG_END_ARGS();
    (void)DesiredAccess;
    (void)CreateOptions;
    (void)IsolationLevel;
    (void)IsolationFlags;
    (void)Timeout;
    (void)Description;

    if (!TransactionHandle) return STATUS_INVALID_PARAMETER;
    *TransactionHandle = NULL;
    transaction_extract_name(ObjectAttributes, name, sizeof(name));

    transaction_lock_acquire();
    if (TmHandle)
    {
        status = tm_resolve_handle_nolock(TmHandle, &tm);
        if (!NT_SUCCESS(status))
        {
            transaction_lock_release();
            return status;
        }
    }

    if (name[0]) tx = tx_find_named_nolock(name);
    if (!tx && Uow) tx = tx_find_uow_nolock(Uow);
    if (tx)
    {
        status = tx_alloc_handle_nolock(tx,
                                        (ObjectAttributes && (ObjectAttributes->Attributes & OBJ_INHERIT)) ? 1 : 0,
                                        TransactionHandle);
        transaction_lock_release();
        return NT_SUCCESS(status) ? STATUS_OBJECT_NAME_EXISTS : status;
    }

    tx = tx_alloc_object_nolock();
    if (!tx)
    {
        transaction_lock_release();
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    transaction_copy_name(tx->name, sizeof(tx->name), name);
    tx->tm = tm;
    tx->has_uow = 1;
    if (Uow) tx->uow = *Uow;
    else guid_generate(&tx->uow);

    status = tx_alloc_handle_nolock(tx,
                                    (ObjectAttributes && (ObjectAttributes->Attributes & OBJ_INHERIT)) ? 1 : 0,
                                    TransactionHandle);
    if (!NT_SUCCESS(status)) memset(tx, 0, sizeof(*tx));
    transaction_lock_release();
    return status;
}

NTSTATUS __stdcall NtOpenTransaction(HANDLE *TransactionHandle, ACCESS_MASK DesiredAccess,
                                     OBJECT_ATTRIBUTES *ObjectAttributes,
                                     GUID_S *Uow, HANDLE TmHandle)
{
    char name[128];
    transaction_manager_object_t *tm = NULL;
    transaction_object_t *tx = NULL;
    NTSTATUS status;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtOpenTransaction");
    DBG_ARG_HEX("TransactionHandle", TransactionHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_HEX("Uow", Uow);
    DBG_SEP(); DBG_ARG_HEX("TmHandle", TmHandle);
    DBG_END_ARGS();
    (void)DesiredAccess;

    if (!TransactionHandle) return STATUS_INVALID_PARAMETER;
    *TransactionHandle = NULL;
    transaction_extract_name(ObjectAttributes, name, sizeof(name));
    if (!name[0] && !Uow) return STATUS_INVALID_PARAMETER;

    transaction_lock_acquire();
    if (TmHandle)
    {
        status = tm_resolve_handle_nolock(TmHandle, &tm);
        if (!NT_SUCCESS(status))
        {
            transaction_lock_release();
            return status;
        }
    }
    if (name[0]) tx = tx_find_named_nolock(name);
    if (!tx && Uow) tx = tx_find_uow_nolock(Uow);
    if (!tx || (tm && tx->tm != tm))
    {
        transaction_lock_release();
        return STATUS_OBJECT_NAME_NOT_FOUND;
    }

    status = tx_alloc_handle_nolock(tx,
                                    (ObjectAttributes && (ObjectAttributes->Attributes & OBJ_INHERIT)) ? 1 : 0,
                                    TransactionHandle);
    transaction_lock_release();
    return status;
}

NTSTATUS __stdcall NtCreateResourceManager(HANDLE *ResourceManagerHandle, ACCESS_MASK DesiredAccess,
                                           HANDLE TmHandle, GUID_S *RmGuid,
                                           OBJECT_ATTRIBUTES *ObjectAttributes,
                                           ULONG CreateOptions, UNICODE_STRING *Description)
{
    char name[128];
    char description[128];
    transaction_manager_object_t *tm = NULL;
    resource_manager_object_t *rm = NULL;
    NTSTATUS status;

    DBG_ENTER("NTDLL", "NtCreateResourceManager");
    DBG_ARG_HEX("ResourceManagerHandle", ResourceManagerHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("TmHandle", TmHandle);
    DBG_SEP(); DBG_ARG_HEX("RmGuid", RmGuid);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_UINT("CreateOptions", CreateOptions);
    DBG_SEP(); DBG_ARG_HEX("Description", Description);
    DBG_END_ARGS();
    (void)DesiredAccess;
    (void)CreateOptions;

    if (!ResourceManagerHandle || !RmGuid) return STATUS_INVALID_PARAMETER;
    *ResourceManagerHandle = NULL;
    transaction_extract_name(ObjectAttributes, name, sizeof(name));
    transaction_extract_unicode_name(Description, description, sizeof(description));

    transaction_lock_acquire();
    status = tm_resolve_handle_nolock(TmHandle, &tm);
    if (!NT_SUCCESS(status))
    {
        transaction_lock_release();
        return (tx_handle_value_is_any_transaction_class(TmHandle) &&
                !tx_handle_value_in_class(TmHandle, MYOS_NT_TM_HANDLE_BASE))
               ? STATUS_OBJECT_TYPE_MISMATCH : status;
    }

    rm = rm_find_guid_nolock(RmGuid);
    if (!rm && name[0]) rm = rm_find_named_nolock(name);
    if (rm && rm->tm == tm)
    {
        status = rm_alloc_handle_nolock(rm,
                                        (ObjectAttributes && (ObjectAttributes->Attributes & OBJ_INHERIT)) ? 1 : 0,
                                        ResourceManagerHandle);
        transaction_lock_release();
        return NT_SUCCESS(status) ? STATUS_OBJECT_NAME_EXISTS : status;
    }

    rm = rm_alloc_object_nolock();
    if (!rm)
    {
        transaction_lock_release();
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    transaction_copy_name(rm->name, sizeof(rm->name), name);
    transaction_copy_name(rm->description, sizeof(rm->description), description);
    rm->tm = tm;
    rm->has_guid = 1;
    rm->guid = *RmGuid;

    status = rm_alloc_handle_nolock(rm,
                                    (ObjectAttributes && (ObjectAttributes->Attributes & OBJ_INHERIT)) ? 1 : 0,
                                    ResourceManagerHandle);
    if (!NT_SUCCESS(status)) memset(rm, 0, sizeof(*rm));
    transaction_lock_release();
    return status;
}

NTSTATUS __stdcall NtOpenResourceManager(HANDLE *ResourceManagerHandle, ACCESS_MASK DesiredAccess,
                                         HANDLE TmHandle, GUID_S *ResourceManagerGuid,
                                         OBJECT_ATTRIBUTES *ObjectAttributes)
{
    transaction_manager_object_t *tm = NULL;
    resource_manager_object_t *rm = NULL;
    NTSTATUS status;

    DBG_ENTER("NTDLL", "NtOpenResourceManager");
    DBG_ARG_HEX("ResourceManagerHandle", ResourceManagerHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("TmHandle", TmHandle);
    DBG_SEP(); DBG_ARG_HEX("ResourceManagerGuid", ResourceManagerGuid);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_END_ARGS();
    (void)DesiredAccess;

    if (!ResourceManagerHandle || !ResourceManagerGuid) return STATUS_INVALID_PARAMETER;
    *ResourceManagerHandle = NULL;

    transaction_lock_acquire();
    status = tm_resolve_handle_nolock(TmHandle, &tm);
    if (!NT_SUCCESS(status))
    {
        transaction_lock_release();
        return (tx_handle_value_is_any_transaction_class(TmHandle) &&
                !tx_handle_value_in_class(TmHandle, MYOS_NT_TM_HANDLE_BASE))
               ? STATUS_OBJECT_TYPE_MISMATCH : status;
    }

    rm = rm_find_guid_nolock(ResourceManagerGuid);
    if (!rm || rm->tm != tm)
    {
        transaction_lock_release();
        return STATUS_RESOURCEMANAGER_NOT_FOUND;
    }

    status = rm_alloc_handle_nolock(rm,
                                    (ObjectAttributes && (ObjectAttributes->Attributes & OBJ_INHERIT)) ? 1 : 0,
                                    ResourceManagerHandle);
    transaction_lock_release();
    return status;
}

NTSTATUS __stdcall NtCreateEnlistment(HANDLE *EnlistmentHandle, ACCESS_MASK DesiredAccess,
                                      HANDLE ResourceManagerHandle, HANDLE TransactionHandle,
                                      OBJECT_ATTRIBUTES *ObjectAttributes, ULONG CreateOptions,
                                      NOTIFICATION_MASK NotificationMask, PVOID EnlistmentKey)
{
    char name[128];
    resource_manager_object_t *rm = NULL;
    transaction_object_t *tx = NULL;
    enlistment_object_t *en = NULL;
    NTSTATUS status;

    DBG_ENTER("NTDLL", "NtCreateEnlistment");
    DBG_ARG_HEX("EnlistmentHandle", EnlistmentHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ResourceManagerHandle", ResourceManagerHandle);
    DBG_SEP(); DBG_ARG_HEX("TransactionHandle", TransactionHandle);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_UINT("CreateOptions", CreateOptions);
    DBG_SEP(); DBG_ARG_UINT("NotificationMask", NotificationMask);
    DBG_SEP(); DBG_ARG_HEX("EnlistmentKey", EnlistmentKey);
    DBG_END_ARGS();
    (void)DesiredAccess;

    if (!EnlistmentHandle) return STATUS_INVALID_PARAMETER;
    *EnlistmentHandle = NULL;
    transaction_extract_name(ObjectAttributes, name, sizeof(name));
    status = ntdll_transaction_require_active(TransactionHandle);
    if (!NT_SUCCESS(status)) return status;

    transaction_lock_acquire();
    status = rm_resolve_handle_nolock(ResourceManagerHandle, &rm);
    if (!NT_SUCCESS(status))
    {
        transaction_lock_release();
        return (tx_handle_value_is_any_transaction_class(ResourceManagerHandle) &&
                !tx_handle_value_in_class(ResourceManagerHandle, MYOS_NT_RM_HANDLE_BASE))
               ? STATUS_OBJECT_TYPE_MISMATCH : status;
    }
    status = tx_resolve_handle_nolock(TransactionHandle, &tx);
    if (!NT_SUCCESS(status))
    {
        transaction_lock_release();
        return status;
    }

    if (name[0]) en = en_find_named_nolock(name);
    if (en && en->rm == rm && en->tx == tx)
    {
        status = en_alloc_handle_nolock(en,
                                        (ObjectAttributes && (ObjectAttributes->Attributes & OBJ_INHERIT)) ? 1 : 0,
                                        EnlistmentHandle);
        transaction_lock_release();
        return NT_SUCCESS(status) ? STATUS_OBJECT_NAME_EXISTS : status;
    }

    en = en_alloc_object_nolock();
    if (!en)
    {
        transaction_lock_release();
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    transaction_copy_name(en->name, sizeof(en->name), name);
    en->rm = rm;
    en->tx = tx;
    en->guid = tx->uow;
    en->create_options = CreateOptions;
    en->notification_mask = NotificationMask;
    en->enlistment_key = (uintptr_t)EnlistmentKey;

    status = en_alloc_handle_nolock(en,
                                    (ObjectAttributes && (ObjectAttributes->Attributes & OBJ_INHERIT)) ? 1 : 0,
                                    EnlistmentHandle);
    if (!NT_SUCCESS(status)) memset(en, 0, sizeof(*en));
    transaction_lock_release();
    return status;
}

NTSTATUS __stdcall NtOpenEnlistment(HANDLE *EnlistmentHandle, ACCESS_MASK DesiredAccess,
                                    HANDLE ResourceManagerHandle, GUID_S *EnlistmentGuid,
                                    OBJECT_ATTRIBUTES *ObjectAttributes)
{
    resource_manager_object_t *rm = NULL;
    enlistment_object_t *en = NULL;
    NTSTATUS status;

    DBG_ENTER("NTDLL", "NtOpenEnlistment");
    DBG_ARG_HEX("EnlistmentHandle", EnlistmentHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ResourceManagerHandle", ResourceManagerHandle);
    DBG_SEP(); DBG_ARG_HEX("EnlistmentGuid", EnlistmentGuid);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_END_ARGS();
    (void)DesiredAccess;

    if (!EnlistmentHandle || !EnlistmentGuid) return STATUS_INVALID_PARAMETER;
    *EnlistmentHandle = NULL;

    transaction_lock_acquire();
    status = rm_resolve_handle_nolock(ResourceManagerHandle, &rm);
    if (!NT_SUCCESS(status))
    {
        transaction_lock_release();
        return (tx_handle_value_is_any_transaction_class(ResourceManagerHandle) &&
                !tx_handle_value_in_class(ResourceManagerHandle, MYOS_NT_RM_HANDLE_BASE))
               ? STATUS_OBJECT_TYPE_MISMATCH : status;
    }
    en = en_find_guid_nolock(EnlistmentGuid);
    if (!en || en->rm != rm)
    {
        transaction_lock_release();
        return STATUS_ENLISTMENT_NOT_FOUND;
    }

    status = en_alloc_handle_nolock(en,
                                    (ObjectAttributes && (ObjectAttributes->Attributes & OBJ_INHERIT)) ? 1 : 0,
                                    EnlistmentHandle);
    transaction_lock_release();
    return status;
}

NTSTATUS __stdcall NtClearAllSavepointsTransaction(HANDLE TransactionHandle)
{
    transaction_object_t *tx = NULL;
    NTSTATUS status;

    DBG_ENTER("NTDLL", "NtClearAllSavepointsTransaction");
    DBG_ARG_HEX("TransactionHandle", TransactionHandle);
    DBG_END_ARGS();

    transaction_lock_acquire();
    status = tx_resolve_handle_nolock(TransactionHandle, &tx);
    if (!NT_SUCCESS(status))
    {
        transaction_lock_release();
        return (tx_handle_value_is_any_transaction_class(TransactionHandle) &&
                !tx_handle_value_in_class(TransactionHandle, MYOS_NT_TX_HANDLE_BASE))
               ? STATUS_OBJECT_TYPE_MISMATCH : status;
    }
    if (tx->state == MYOS_TX_STATE_COMMITTED)
    {
        transaction_lock_release();
        return STATUS_TRANSACTION_ALREADY_COMMITTED;
    }
    if (tx->state == MYOS_TX_STATE_ABORTED)
    {
        transaction_lock_release();
        return STATUS_TRANSACTION_ALREADY_ABORTED;
    }
    tx->savepoint_count = 0;
    transaction_lock_release();
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtClearSavepointTransaction(HANDLE TransactionHandle, ULONG SavepointId)
{
    transaction_object_t *tx = NULL;
    NTSTATUS status;

    DBG_ENTER("NTDLL", "NtClearSavepointTransaction");
    DBG_ARG_HEX("TransactionHandle", TransactionHandle);
    DBG_SEP(); DBG_ARG_UINT("SavepointId", SavepointId);
    DBG_END_ARGS();

    transaction_lock_acquire();
    status = tx_resolve_handle_nolock(TransactionHandle, &tx);
    if (!NT_SUCCESS(status))
    {
        transaction_lock_release();
        return (tx_handle_value_is_any_transaction_class(TransactionHandle) &&
                !tx_handle_value_in_class(TransactionHandle, MYOS_NT_TX_HANDLE_BASE))
               ? STATUS_OBJECT_TYPE_MISMATCH : status;
    }
    if (tx->state == MYOS_TX_STATE_COMMITTED)
    {
        transaction_lock_release();
        return STATUS_TRANSACTION_ALREADY_COMMITTED;
    }
    if (tx->state == MYOS_TX_STATE_ABORTED)
    {
        transaction_lock_release();
        return STATUS_TRANSACTION_ALREADY_ABORTED;
    }
    for (ULONG i = 0; i < tx->savepoint_count; ++i)
    {
        if (tx->savepoints[i] != SavepointId) continue;
        for (; i + 1 < tx->savepoint_count; ++i)
            tx->savepoints[i] = tx->savepoints[i + 1];
        tx->savepoint_count--;
        transaction_lock_release();
        return STATUS_SUCCESS;
    }
    transaction_lock_release();
    return STATUS_NOT_FOUND;
}

NTSTATUS __stdcall NtCommitTransaction(HANDLE TransactionHandle, BOOLEAN Wait)
{
    transaction_object_t *tx = NULL;
    uintptr_t tx_key = 0;
    NTSTATUS status;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtCommitTransaction");
    DBG_ARG_HEX("TransactionHandle", TransactionHandle);
    DBG_SEP(); DBG_ARG_UINT("Wait", Wait);
    DBG_END_ARGS();
    (void)Wait;

    transaction_lock_acquire();
    status = tx_resolve_handle_nolock(TransactionHandle, &tx);
    if (!NT_SUCCESS(status))
    {
        transaction_lock_release();
        return (tx_handle_value_is_any_transaction_class(TransactionHandle) &&
                !tx_handle_value_in_class(TransactionHandle, MYOS_NT_TX_HANDLE_BASE))
               ? STATUS_OBJECT_TYPE_MISMATCH : status;
    }
    if (tx->state == MYOS_TX_STATE_ABORTED)
    {
        transaction_lock_release();
        return STATUS_TRANSACTION_ALREADY_ABORTED;
    }
    if (tx->state == MYOS_TX_STATE_COMMITTED)
    {
        transaction_lock_release();
        return STATUS_TRANSACTION_ALREADY_COMMITTED;
    }
    tx_key = (uintptr_t)tx;
    transaction_lock_release();

    status = ntdll_registry_transaction_commit(tx_key);
    if (!NT_SUCCESS(status)) return status;

    transaction_lock_acquire();
    tx = tx_from_key_nolock(tx_key);
    if (!tx)
    {
        transaction_lock_release();
        return STATUS_INVALID_HANDLE;
    }
    if (tx->state == MYOS_TX_STATE_ABORTED)
    {
        transaction_lock_release();
        return STATUS_TRANSACTION_ALREADY_ABORTED;
    }
    tx->state = MYOS_TX_STATE_COMMITTED;
    transaction_lock_release();
    return STATUS_SUCCESS;
}

NTSTATUS __stdcall NtRollbackTransaction(HANDLE TransactionHandle, BOOLEAN Wait)
{
    transaction_object_t *tx = NULL;
    uintptr_t tx_key = 0;
    NTSTATUS status;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtRollbackTransaction");
    DBG_ARG_HEX("TransactionHandle", TransactionHandle);
    DBG_SEP(); DBG_ARG_UINT("Wait", Wait);
    DBG_END_ARGS();
    (void)Wait;

    transaction_lock_acquire();
    status = tx_resolve_handle_nolock(TransactionHandle, &tx);
    if (!NT_SUCCESS(status))
    {
        transaction_lock_release();
        return (tx_handle_value_is_any_transaction_class(TransactionHandle) &&
                !tx_handle_value_in_class(TransactionHandle, MYOS_NT_TX_HANDLE_BASE))
               ? STATUS_OBJECT_TYPE_MISMATCH : status;
    }
    if (tx->state == MYOS_TX_STATE_COMMITTED)
    {
        transaction_lock_release();
        return STATUS_TRANSACTION_ALREADY_COMMITTED;
    }
    if (tx->state == MYOS_TX_STATE_ABORTED)
    {
        transaction_lock_release();
        return STATUS_TRANSACTION_ALREADY_ABORTED;
    }
    tx_key = (uintptr_t)tx;
    transaction_lock_release();

    ntdll_registry_transaction_rollback(tx_key);

    transaction_lock_acquire();
    tx = tx_from_key_nolock(tx_key);
    if (!tx)
    {
        transaction_lock_release();
        return STATUS_INVALID_HANDLE;
    }
    if (tx->state == MYOS_TX_STATE_COMMITTED)
    {
        transaction_lock_release();
        return STATUS_TRANSACTION_ALREADY_COMMITTED;
    }
    tx->state = MYOS_TX_STATE_ABORTED;
    transaction_lock_release();
    return STATUS_SUCCESS;
}
