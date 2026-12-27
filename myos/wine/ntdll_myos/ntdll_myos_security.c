/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_security.c - Security/Token support for Wine on MyOS */
#include "ntdll_myos_helpers.h"
#include "ntdll_myos_handles.h"   /* NT handle ranges (A4) */
#include "ntdll_myos_win32srv.h"
#include "dll_debug.h"

typedef struct _SID {
    UCHAR Revision;
    UCHAR SubAuthorityCount;
    UCHAR IdentifierAuthority[6];
    ULONG SubAuthority[4];
} SID, *PSID;

typedef struct _SID_HEADER_MIN {
    UCHAR Revision;
    UCHAR SubAuthorityCount;
    UCHAR IdentifierAuthority[6];
    ULONG SubAuthority[1];
} SID_HEADER_MIN, *PSID_HEADER_MIN;

typedef struct _SID_AND_ATTRIBUTES {
    PSID  Sid;
    ULONG Attributes;
} SID_AND_ATTRIBUTES;

typedef struct _TOKEN_USER {
    SID_AND_ATTRIBUTES User;
} TOKEN_USER;

typedef struct _TOKEN_GROUPS {
    ULONG GroupCount;
    SID_AND_ATTRIBUTES Groups[1];
} TOKEN_GROUPS;

typedef struct _LUID {
    ULONG LowPart;
    LONG  HighPart;
} LUID;

typedef struct _LUID_AND_ATTRIBUTES {
    LUID  Luid;
    ULONG Attributes;
} LUID_AND_ATTRIBUTES;

typedef struct _TOKEN_PRIVILEGES {
    ULONG PrivilegeCount;
    LUID_AND_ATTRIBUTES Privileges[1];
} TOKEN_PRIVILEGES;

typedef struct _TOKEN_OWNER {
    PSID Owner;
} TOKEN_OWNER;

typedef struct _TOKEN_PRIMARY_GROUP {
    PSID PrimaryGroup;
} TOKEN_PRIMARY_GROUP;

typedef struct _ACL_MIN {
    UCHAR  AclRevision;
    UCHAR  Sbz1;
    USHORT AclSize;
    USHORT AceCount;
    USHORT Sbz2;
} ACL_MIN, *PACL_MIN;

typedef struct _TOKEN_DEFAULT_DACL {
    PACL_MIN DefaultDacl;
} TOKEN_DEFAULT_DACL;

typedef struct _SECURITY_DESCRIPTOR_MIN {
    UCHAR    Revision;
    UCHAR    Sbz1;
    USHORT   Control;
    PVOID    Owner;
    PVOID    Group;
    PACL_MIN Sacl;
    PACL_MIN Dacl;
} SECURITY_DESCRIPTOR_MIN;

typedef struct _TOKEN_ELEVATION {
    ULONG TokenIsElevated;
} TOKEN_ELEVATION;

typedef struct _TOKEN_LINKED_TOKEN {
    HANDLE LinkedToken;
} TOKEN_LINKED_TOKEN;

typedef struct _TOKEN_ORIGIN {
    LUID OriginatingLogonSession;
} TOKEN_ORIGIN;

typedef struct _TOKEN_MANDATORY_LABEL {
    SID_AND_ATTRIBUTES Label;
} TOKEN_MANDATORY_LABEL;

typedef struct _TOKEN_MANDATORY_POLICY {
    ULONG Policy;
} TOKEN_MANDATORY_POLICY;

typedef struct _TOKEN_APPCONTAINER_INFORMATION {
    PSID TokenAppContainer;
} TOKEN_APPCONTAINER_INFORMATION;

typedef struct _LARGE_INTEGER_MIN {
    LONGLONG QuadPart;
} LARGE_INTEGER_MIN;

typedef struct _TOKEN_STATISTICS {
    LUID              TokenId;
    LUID              AuthenticationId;
    LARGE_INTEGER_MIN ExpirationTime;
    ULONG             TokenType;
    ULONG             ImpersonationLevel;
    ULONG             DynamicCharged;
    ULONG             DynamicAvailable;
    ULONG             GroupCount;
    ULONG             PrivilegeCount;
    LUID              ModifiedId;
} TOKEN_STATISTICS;

typedef struct _TOKEN_SOURCE_MIN {
    char SourceName[8];
    LUID SourceIdentifier;
} TOKEN_SOURCE_MIN;

typedef struct _SECURITY_QUALITY_OF_SERVICE_MIN {
    ULONG Length;
    ULONG ImpersonationLevel;
    UCHAR ContextTrackingMode;
    UCHAR EffectiveOnly;
    UCHAR _pad[2];
} SECURITY_QUALITY_OF_SERVICE_MIN;

typedef struct _OBJECT_ATTRIBUTES_MIN {
    ULONG           Length;
    HANDLE          RootDirectory;
    UNICODE_STRING *ObjectName;
    ULONG           Attributes;
    PVOID           SecurityDescriptor;
    PVOID           SecurityQualityOfService;
} OBJECT_ATTRIBUTES_MIN;

#define TOKEN_SESSION_ID_CLASS            12
#define TokenPrimary                       1
#define TokenImpersonation                 2
#define TOKEN_IMP_LEVEL_ANONYMOUS          0
#define TOKEN_IMP_LEVEL_IDENTIFICATION     1
#define TOKEN_IMP_LEVEL_IMPERSONATION      2
#define TOKEN_IMP_LEVEL_DELEGATION         3

#define SE_PRIVILEGE_ENABLED_BY_DEFAULT  0x00000001
#define SE_PRIVILEGE_ENABLED             0x00000002
#define SE_PRIVILEGE_REMOVED             0x00000004

#define SE_SECURITY_PRIVILEGE             8
#define SE_TAKE_OWNERSHIP_PRIVILEGE       9
#define SE_SHUTDOWN_PRIVILEGE            19
#define SE_DEBUG_PRIVILEGE               20
#define SE_IMPERSONATE_PRIVILEGE         29

#define TOKEN_ELEVATION_TYPE_DEFAULT      1
#ifndef STATUS_NO_SUCH_LOGON_SESSION
#define STATUS_NO_SUCH_LOGON_SESSION ((NTSTATUS)0xC000005F)
#endif
#define TOKEN_ELEVATION_TYPE_FULL         2
#define TOKEN_ELEVATION_TYPE_LIMITED      3
#define TOKEN_SOURCE_LENGTH               8
#define SE_GROUP_LOGON_ID                 0xc0000000u
#define SE_GROUP_INTEGRITY                0x00000020
#define SE_GROUP_INTEGRITY_ENABLED        0x00000040
#define TOKEN_MANDATORY_POLICY_NO_WRITEUP 0x00000001
#define SECURITY_MANDATORY_MEDIUM_RID     0x00002000
#define SECURITY_MANDATORY_HIGH_RID       0x00003000
#define SECURITY_MANDATORY_SYSTEM_RID     0x00004000

#ifndef TokenSource
#define TokenSource 7
#endif
#ifndef TokenSessionId
#define TokenSessionId 12
#endif
#ifndef TokenSandBoxInert
#define TokenSandBoxInert 15
#endif
#ifndef TokenOrigin
#define TokenOrigin 17
#endif
#ifndef TokenHasRestrictions
#define TokenHasRestrictions 21
#endif
#ifndef TokenVirtualizationAllowed
#define TokenVirtualizationAllowed 23
#endif
#ifndef TokenVirtualizationEnabled
#define TokenVirtualizationEnabled 24
#endif
#ifndef TokenIntegrityLevel
#define TokenIntegrityLevel 25
#endif
#ifndef TokenUIAccess
#define TokenUIAccess 26
#endif
#ifndef TokenMandatoryPolicy
#define TokenMandatoryPolicy 27
#endif
#ifndef TokenIsAppContainer
#define TokenIsAppContainer 29
#endif
#ifndef TokenAppContainerSid
#define TokenAppContainerSid 31
#endif

typedef struct privilege_map_entry {
    uint32_t myos_mask;
    ULONG    luid_low;
} privilege_map_entry_t;

static const privilege_map_entry_t privilege_map[] = {
    { MYOS_PRIV_SECURITY,       SE_SECURITY_PRIVILEGE },
    { MYOS_PRIV_TAKE_OWNERSHIP, SE_TAKE_OWNERSHIP_PRIVILEGE },
    { MYOS_PRIV_SHUTDOWN,       SE_SHUTDOWN_PRIVILEGE },
    { MYOS_PRIV_DEBUG,          SE_DEBUG_PRIVILEGE },
    { MYOS_PRIV_IMPERSONATE,    SE_IMPERSONATE_PRIVILEGE },
};

#define CURRENT_PROCESS_TOKEN_PSEUDO_VALUE   ((intptr_t)~(uintptr_t)3u)
#define CURRENT_THREAD_TOKEN_PSEUDO_VALUE    ((intptr_t)~(uintptr_t)4u)
#define CURRENT_EFFECTIVE_TOKEN_PSEUDO_VALUE ((intptr_t)~(uintptr_t)5u)
#define MAX_APPCONTAINER_SID_BYTES           68
#define TOKEN_GROUP_INITIAL_SLOTS            8
#define TOKEN_METADATA_INITIAL_SLOTS         256
#define HANDLE_SECURITY_INITIAL_SLOTS        256

#define SECURITY_DESCRIPTOR_REVISION         1
#define OWNER_SECURITY_INFORMATION           0x00000001UL
#define GROUP_SECURITY_INFORMATION           0x00000002UL
#define DACL_SECURITY_INFORMATION            0x00000004UL
#define SACL_SECURITY_INFORMATION            0x00000008UL
#define LABEL_SECURITY_INFORMATION           0x00000010UL
#define BASIC_SECURITY_INFORMATION_MASK \
    (OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | \
     DACL_SECURITY_INFORMATION | SACL_SECURITY_INFORMATION)


extern int ntdll_myos_resolve_thread_handle(HANDLE, int *);
extern int console_is_handle(HANDLE);
extern int ntdll_job_handle_in_range(HANDLE handle);
extern int ntdll_debug_handle_in_range(HANDLE handle);
extern int ntdll_transaction_handle_in_range(HANDLE handle);
extern int ntdll_keyed_event_handle_in_range(HANDLE handle);
extern int ntdll_iocp_handle_in_range(HANDLE handle);
extern int ntdll_lpc_handle_in_range(HANDLE handle);
extern int ntdll_wait_packet_handle_in_range(HANDLE handle);
extern int ntdll_win32srv_handle_get_inherit(HANDLE handle, int *inherit_out);
extern int ntdll_win32srv_raw_handle_get_inherit(uint32_t handle, int *inherit_out);
extern int ntdll_get_named_pipe_handle_info(HANDLE handle, int *endpoint_id,
                                            ULONG *read_mode, ULONG *completion_mode);
extern int ntdll_get_fd_from_handle(HANDLE handle);
extern int ntdll_get_dir_handle_path(HANDLE handle, char *out, size_t out_len);
extern int ntdll_get_file_handle_path(HANDLE handle, char *out, size_t out_len);
extern void * __attribute__((stdcall)) RtlAllocateHeap(HANDLE, ULONG, ULONG_PTR);
extern unsigned char __attribute__((stdcall)) RtlFreeHeap(HANDLE, ULONG, void *);
typedef struct _PEB_MIN {
    unsigned char _pad[0x30];
    HANDLE ProcessHeap;
} PEB_MIN;
extern PEB_MIN * __attribute__((stdcall)) RtlGetCurrentPeb(void);
extern NTSTATUS __attribute__((stdcall)) RtlMakeSelfRelativeSD(void *, void *, DWORD *);
#ifndef STATUS_INVALID_SECURITY_DESCR
#define STATUS_INVALID_SECURITY_DESCR ((NTSTATUS)0xC0000079)
#endif
extern NTSTATUS __attribute__((stdcall)) RtlCreateSecurityDescriptor(void *, DWORD);
extern NTSTATUS __attribute__((stdcall)) RtlQuerySecurityObject(void *, ULONG, void *, ULONG, ULONG *);
extern NTSTATUS __attribute__((stdcall)) RtlSetSecurityObject(ULONG, void *, void **, void *, void *);
extern NTSTATUS __attribute__((stdcall)) RtlDeleteSecurityObject(void **);

static NTSTATUS wrap_token_handle(int token_id, HANDLE *token_handle);
static NTSTATUS token_query_basic_ulong(ULONG value, PVOID info, ULONG len, PULONG retlen);

typedef struct token_metadata_group {
    ULONG sid_len;
    ULONG attributes;
    unsigned char sid[MAX_APPCONTAINER_SID_BYTES];
} token_metadata_group_t;

typedef struct token_metadata {
    int active;
    ULONG user_sid_len;
    ULONG user_attributes;
    unsigned char user_sid[MAX_APPCONTAINER_SID_BYTES];
    ULONG owner_sid_len;
    unsigned char owner_sid[MAX_APPCONTAINER_SID_BYTES];
    ULONG primary_group_sid_len;
    unsigned char primary_group_sid[MAX_APPCONTAINER_SID_BYTES];
    ULONG default_dacl_len;
    ULONG default_dacl_capacity;
    unsigned char *default_dacl;
    int default_dacl_null;   /* a program set "no default DACL" itself */
    ULONG group_count;
    ULONG group_capacity;
    token_metadata_group_t *groups;
    TOKEN_SOURCE_MIN source;
    LUID auth_id;
    LARGE_INTEGER_MIN expiration_time;
    LUID origin;
    uint32_t myos_user_sid;
    int myos_group_count;
    int myos_group_capacity;
    uint32_t *myos_groups;
    uint32_t myos_present_privileges;
} token_metadata_t;

static ntdll_myos_slot_table_t token_metadata_slots;

typedef struct handle_security_entry {
    int    active;
    HANDLE handle;
    void  *sd;
    ULONG  label_mask, label_rid;       /* an integrity label the program has written (mask | 0x80000000), 0 = the default one */
} handle_security_entry_t;

static ntdll_myos_slot_table_t handle_security_slots;

static token_metadata_t *token_metadata_slot(int token_id)
{
    if (token_id < 0) return NULL;
    return (token_metadata_t *)ntdll_myos_slot_table_get(&token_metadata_slots, (size_t)token_id);
}

static int token_metadata_ensure_slot(int token_id)
{
    if (token_id < 0) return 0;
    return ntdll_myos_slot_table_ensure(&token_metadata_slots, (size_t)token_id,
                                        TOKEN_METADATA_INITIAL_SLOTS, sizeof(token_metadata_t));
}

static handle_security_entry_t *handle_security_slot(int slot)
{
    if (slot < 0) return NULL;
    return (handle_security_entry_t *)ntdll_myos_slot_table_get(&handle_security_slots, (size_t)slot);
}

static int handle_security_ensure_slot(int slot)
{
    if (slot < 0) return 0;
    return ntdll_myos_slot_table_ensure(&handle_security_slots, (size_t)slot,
                                        HANDLE_SECURITY_INITIAL_SLOTS, sizeof(handle_security_entry_t));
}

static void token_metadata_reset_storage(token_metadata_t *meta)
{
    token_metadata_group_t *groups;
    uint32_t *myos_groups;
    unsigned char *default_dacl;
    ULONG group_capacity;
    int myos_group_capacity;
    ULONG default_dacl_capacity;

    if (!meta) return;
    groups = meta->groups;
    group_capacity = meta->group_capacity;
    myos_groups = meta->myos_groups;
    myos_group_capacity = meta->myos_group_capacity;
    default_dacl = meta->default_dacl;
    default_dacl_capacity = meta->default_dacl_capacity;
    if (groups && group_capacity) memset(groups, 0, group_capacity * sizeof(*groups));
    if (myos_groups && myos_group_capacity > 0)
        memset(myos_groups, 0, (size_t)myos_group_capacity * sizeof(*myos_groups));
    if (default_dacl && default_dacl_capacity)
        memset(default_dacl, 0, default_dacl_capacity);
    memset(meta, 0, sizeof(*meta));
    meta->groups = groups;
    meta->group_capacity = group_capacity;
    meta->myos_groups = myos_groups;
    meta->myos_group_capacity = myos_group_capacity;
    meta->default_dacl = default_dacl;
    meta->default_dacl_capacity = default_dacl_capacity;
}

static int token_metadata_ensure_group_capacity(token_metadata_t *meta, ULONG needed)
{
    ULONG old_capacity, new_capacity;
    size_t bytes;
    token_metadata_group_t *new_groups;

    if (!meta) return 0;
    if (meta->group_capacity >= needed) return 1;
    old_capacity = meta->group_capacity;
    new_capacity = old_capacity ? old_capacity : TOKEN_GROUP_INITIAL_SLOTS;
    while (new_capacity < needed)
    {
        if (new_capacity > 0x40000000u) return 0;
        new_capacity *= 2;
    }
    if (ntdll_myos_size_mul_overflow(new_capacity, sizeof(*new_groups), &bytes)) return 0;
    new_groups = (token_metadata_group_t *)ntdll_myos_zalloc(bytes);
    if (!new_groups) return 0;
    if (meta->groups && old_capacity)
    {
        memcpy(new_groups, meta->groups, old_capacity * sizeof(*new_groups));
        myos_free(meta->groups);
    }
    meta->groups = new_groups;
    meta->group_capacity = new_capacity;
    return 1;
}

static int token_metadata_ensure_myos_group_capacity(token_metadata_t *meta, int needed)
{
    int old_capacity, new_capacity;
    size_t bytes;
    uint32_t *new_groups;

    if (!meta || needed < 0) return 0;
    if (meta->myos_group_capacity >= needed) return 1;
    old_capacity = meta->myos_group_capacity;
    new_capacity = old_capacity ? old_capacity : TOKEN_GROUP_INITIAL_SLOTS;
    while (new_capacity < needed)
    {
        if (new_capacity > 0x40000000) return 0;
        new_capacity *= 2;
    }
    if (ntdll_myos_size_mul_overflow((size_t)new_capacity, sizeof(*new_groups), &bytes)) return 0;
    new_groups = (uint32_t *)ntdll_myos_zalloc(bytes);
    if (!new_groups) return 0;
    if (meta->myos_groups && old_capacity)
    {
        memcpy(new_groups, meta->myos_groups, (size_t)old_capacity * sizeof(*new_groups));
        myos_free(meta->myos_groups);
    }
    meta->myos_groups = new_groups;
    meta->myos_group_capacity = new_capacity;
    return 1;
}

static int token_metadata_ensure_dacl_capacity(token_metadata_t *meta, ULONG needed)
{
    ULONG old_capacity, new_capacity;
    unsigned char *new_dacl;

    if (!meta) return 0;
    if (meta->default_dacl_capacity >= needed) return 1;
    old_capacity = meta->default_dacl_capacity;
    new_capacity = old_capacity ? old_capacity : 1024;
    while (new_capacity < needed)
    {
        if (new_capacity > 0x40000000u) return 0;
        new_capacity *= 2;
    }
    new_dacl = (unsigned char *)ntdll_myos_zalloc(new_capacity);
    if (!new_dacl) return 0;
    if (meta->default_dacl && old_capacity)
    {
        memcpy(new_dacl, meta->default_dacl, old_capacity);
        myos_free(meta->default_dacl);
    }
    meta->default_dacl = new_dacl;
    meta->default_dacl_capacity = new_capacity;
    return 1;
}

static HANDLE normalize_security_handle(HANDLE handle)
{
    intptr_t raw = (intptr_t)handle;
    intptr_t decoded;

    if (raw <= 0) return handle;
    if (wsr_is_client_handle(handle)) return handle;
    if (console_is_handle(handle)) return handle;
    if (myos_handle_get_type((int)raw) != 0 || myos_handle_get_inheritable((int)raw) >= 0)
        return handle;

    decoded = raw & ~(intptr_t)3;
    if (decoded != raw &&
        (myos_handle_get_type((int)decoded) != 0 ||
         myos_handle_get_inheritable((int)decoded) >= 0))
        return (HANDLE)decoded;
    return handle;
}

/* mutexes, semaphores and kernel events: Get/SetSecurityInfo(SE_KERNEL_OBJECT).  They were "invalid
 * handles" here, and .NET turns ERROR_INVALID_HANDLE into "The supplied handle is invalid. This can
 * happen when trying to set an ACL on an anonymous kernel object." - Visual Studio's MEF host
 * (a named mutex with a MutexSecurity) gave up and SComponentModel was not available. */
static int security_handle_is_kernel_sync(HANDLE handle)
{
    intptr_t value = (intptr_t)handle;
    int type;
    if (value <= 0 || value > 0xFFFC) return 0;
    type = myos_handle_get_type((int)value);
    return type == MYOS_HANDLE_TYPE_MUTEX || type == MYOS_HANDLE_TYPE_SEM || type == MYOS_HANDLE_TYPE_EVENT;
}

static ULONG nt_sid_size_from_myos_sid(uint32_t myos_sid);
static ULONG nt_sid_from_myos_sid(uint32_t myos_sid, SID *sid);
static int security_handle_is_token(HANDLE handle);
static int is_tracked_win32srv_security_handle(HANDLE handle);
NTSTATUS ntdll_myos_token_handle_to_id(HANDLE token_handle, int *token_id);

/* What the default descriptor of an object says: full = its "everything" right, who = the entries of its list. */
#define SD_WHO_OWNER   1
#define SD_WHO_SYSTEM  2
#define SD_WHO_ADMINS  4
#define SD_WHO_ASK     8        /* Authenticated Users may ask for the few harmless facts (0x1000) */
static ULONG default_object_rights(HANDLE handle, int *who)
{
    intptr_t v = (intptr_t)handle;
    *who = SD_WHO_OWNER | SD_WHO_SYSTEM | SD_WHO_ADMINS;
    if (security_handle_is_token(handle)) return 0x000F01FF;                                 /* TOKEN_ALL_ACCESS */
    if (v == -1 || v == -2 || (v > 0 && myos_handle_get_type((int)v) == MYOS_HANDLE_TYPE_TASK)) { *who |= SD_WHO_ASK; return 0x001FFFFF; }
    if (ntdll_job_handle_in_range(handle)) return 0x001F003F;                                /* JOB_OBJECT_ALL_ACCESS */
    if (security_handle_is_kernel_sync(handle) || is_tracked_win32srv_security_handle(handle)) { *who = SD_WHO_OWNER | SD_WHO_SYSTEM; return 0x001F0003; }
    return 0;
}

/* The descriptor an object gets when nobody gave it one: owner = the process's account, group Users,
 * and the access list Windows gives that kind of object (build/apptest/apps/objsd.c prints them all): a token,
 * a process or a thread has one too - Microsoft Edge reads the list of the AppContainer token it has just made and
 * starts no page process when there is none.  An AppContainer token's list also names its container.
 * Self-relative, into sd (at least 320 bytes); returns its length. */
static ULONG default_object_sd(unsigned char *sd, ULONG cap, HANDLE handle)
{
    static const unsigned char sid_system[12] = { 1, 1, 0, 0, 0, 0, 0, 5,  18, 0, 0, 0 };
    static const unsigned char sid_users[16]  = { 1, 2, 0, 0, 0, 0, 0, 5,  32, 0, 0, 0,  0x21, 0x02, 0, 0 };
    static const unsigned char sid_admins[16] = { 1, 2, 0, 0, 0, 0, 0, 5,  32, 0, 0, 0,  0x20, 0x02, 0, 0 };
    static const unsigned char sid_known[12]  = { 1, 1, 0, 0, 0, 0, 0, 5,  11, 0, 0, 0 };
    unsigned char owner[80];
    ULONG owner_len = 0, pos = 20, acl_pos, full;
    uint32_t user = 0;
    int tok = myos_token_open_process((uint32_t)myos_get_pid()), who;

    if (cap < 320 || !(full = default_object_rights(handle, &who))) return 0;
    if (tok >= 0 && myos_token_get_user(tok, &user, sizeof(user)) >= 0 && nt_sid_size_from_myos_sid(user) <= sizeof(owner))
        owner_len = nt_sid_from_myos_sid(user, (SID *)owner);
    if (!owner_len) { memcpy(owner, sid_system, sizeof(sid_system)); owner_len = sizeof(sid_system); }
    memset(sd, 0, cap);
    sd[0] = 1;
    sd[2] = 0x04; sd[3] = 0x80;                      /* SE_DACL_PRESENT | SE_SELF_RELATIVE */
    *(ULONG *)(sd + 4) = pos; memcpy(sd + pos, owner, owner_len); pos += owner_len;
    *(ULONG *)(sd + 8) = pos; memcpy(sd + pos, sid_users, sizeof(sid_users)); pos += sizeof(sid_users);
    acl_pos = pos;
    *(ULONG *)(sd + 16) = acl_pos;
    pos += 8;
#define SD_ACE(sid_ptr, sid_len, mask) do { \
        *(USHORT *)(sd + pos + 2) = (USHORT)(8 + (sid_len)); *(ULONG *)(sd + pos + 4) = (mask); \
        memcpy(sd + pos + 8, (sid_ptr), (sid_len)); pos += 8 + (sid_len); sd[acl_pos + 4]++; } while (0)
    SD_ACE(owner, owner_len, full);
    if (who & SD_WHO_ASK) SD_ACE(sid_known, sizeof(sid_known), 0x1000);
    if (who & SD_WHO_ADMINS) SD_ACE(sid_admins, sizeof(sid_admins), full);
    SD_ACE(sid_system, sizeof(sid_system), full);
    if (security_handle_is_token(handle))
    {
        unsigned char box[80];
        int id, len = 0, restricted = 0;
        if (NT_SUCCESS(ntdll_myos_token_handle_to_id(handle, &id)) && myos_token_get_appcontainer(id, NULL, 0, &len, &restricted) > 0 &&
            len >= 8 && len <= (int)sizeof(box) && pos + 8 + (ULONG)len <= cap && myos_token_get_appcontainer(id, box, sizeof(box), &len, &restricted) > 0)
            SD_ACE(box, (ULONG)len, full);
    }
#undef SD_ACE
    sd[acl_pos] = 2;                                 /* ACL_REVISION */
    *(USHORT *)(sd + acl_pos + 2) = (USHORT)(pos - acl_pos);
    return pos;
}

static int security_handle_is_token(HANDLE handle)
{
    intptr_t v = (intptr_t)handle;
    return (v <= -4 && v >= -6) || (v > 0 && v <= 0xFFFC && myos_handle_get_type((int)v) == MYOS_HANDLE_TYPE_TOKEN);
}

/* The integrity label of an object: a token and a job say "nobody from below writes here", a process and a thread "... nor reads", at the level of the
 * process; the other kinds have none (Windows 11: build/apptest/apps/objsd.c).  Chromium's sandbox makes the one of its own token stricter before it starts
 * anything and does not ask whether there is one: Adobe Acrobat ended there as long as it was missing (2026-12-24). */
static handle_security_entry_t *handle_security_find(HANDLE handle);
static handle_security_entry_t *handle_security_get(HANDLE handle);
static ULONG object_label(HANDLE handle, ULONG *rid)
{
    intptr_t v = (intptr_t)handle;
    handle_security_entry_t *entry = handle_security_find(handle);
    int tok, r;

    if (entry && entry->label_mask) { *rid = entry->label_rid; return entry->label_mask & 0x7fffffff; }
    tok = myos_token_open_process((uint32_t)myos_get_pid());
    r = tok >= 0 ? myos_token_integrity(tok) : -1;
    if (tok >= 0) myos_token_close(tok);
    *rid = r > 0 ? (ULONG)r : 0x2000;
    if (security_handle_is_token(handle) || ntdll_job_handle_in_range(handle)) return 1;
    if (v == -1 || v == -2 || (v > 0 && v <= 0xFFFC && myos_handle_get_type((int)v) == MYOS_HANDLE_TYPE_TASK)) return 3;
    return 0;
}
static int object_has_label(HANDLE handle)
{
    intptr_t v = (intptr_t)handle;
    return security_handle_is_token(handle) || ntdll_job_handle_in_range(handle) || v == -1 || v == -2 ||
           (v > 0 && v <= 0xFFFC && myos_handle_get_type((int)v) == MYOS_HANDLE_TYPE_TASK);
}

NTSTATUS ntdll_myos_query_handle_security(HANDLE handle, ULONG info, void *security_descriptor, ULONG length, ULONG *return_length);
/* the parts asked for, and the label behind them */
static NTSTATUS query_security_with_label(HANDLE handle, ULONG info, void *out, ULONG length, ULONG *return_length)
{
    unsigned char sd[1024];
    ULONG len = 20, rid, mask = object_label(handle, &rid), need;
    NTSTATUS status;

    info &= ~(LABEL_SECURITY_INFORMATION | SACL_SECURITY_INFORMATION);
    memset(sd, 0, sizeof(sd));
    if (info)
    {
        status = ntdll_myos_query_handle_security(handle, info, sd, sizeof(sd) - 28, &len);
        if (!NT_SUCCESS(status)) return status == STATUS_BUFFER_TOO_SMALL ? STATUS_NOT_SUPPORTED : status;
    }
    else { sd[0] = 1; sd[3] = 0x80; }
    len = (len + 3) & ~3u;
    need = len + 28;
    if (return_length) *return_length = need;
    if (!out || length < need) return STATUS_BUFFER_TOO_SMALL;
    *(USHORT *)(sd + 2) |= 0x0810;                                      /* there is a SACL, inherited as such lists are */
    *(ULONG *)(sd + 12) = len;
    sd[len] = 2; *(USHORT *)(sd + len + 2) = 28; sd[len + 4] = 1;       /* one entry */
    sd[len + 8] = 0x11; *(USHORT *)(sd + len + 10) = 20; *(ULONG *)(sd + len + 12) = mask;
    sd[len + 16] = 1; sd[len + 17] = 1; sd[len + 23] = 16; *(ULONG *)(sd + len + 24) = rid;
    memcpy(out, sd, need);
    return STATUS_SUCCESS;
}

/* the label a program writes: SYSTEM_MANDATORY_LABEL_ACE of the descriptor's SACL */
static NTSTATUS set_security_label(HANDLE handle, const void *descriptor)
{
    const unsigned char *sd = descriptor, *acl, *ace;
    handle_security_entry_t *entry;
    USHORT control = *(const USHORT *)(sd + 2), size;
    int i;

    if (!(control & 0x10)) return STATUS_INVALID_PARAMETER;
    if (control & 0x8000) acl = *(const ULONG *)(sd + 12) ? sd + *(const ULONG *)(sd + 12) : NULL;
    else acl = *(const unsigned char * const *)(sd + 3 * sizeof(void *));
    if (!acl) return STATUS_SUCCESS;
    size = *(const USHORT *)(acl + 2);
    for (i = 0, ace = acl + 8; i < *(const USHORT *)(acl + 4) && ace + 20 <= acl + size; i++, ace += *(const USHORT *)(ace + 2))
    {
        if (*(const USHORT *)(ace + 2) < 8) break;
        if (ace[0] != 0x11 || ace[9] != 1 || ace[15] != 16) continue;
        if (!(entry = handle_security_get(handle))) return STATUS_NO_MEMORY;
        entry->handle = handle;
        entry->label_mask = (*(const ULONG *)(ace + 4) & 7) | 0x80000000;
        entry->label_rid = *(const ULONG *)(ace + 16);
        return STATUS_SUCCESS;
    }
    return STATUS_SUCCESS;
}

static int is_valid_security_handle(HANDLE handle)
{
    intptr_t value;
    char path[4];

    handle = normalize_security_handle(handle);
    value = (intptr_t)handle;

    /* processes and threads (the pseudo handles and kernel task handles; the descriptor is kept per
     * handle): the Cygwin / MSYS2 runtime sets the DACL of its own process at start, and every Git
     * Bash run printed "cygheap_user::init: NtSetSecurityObject, 0xC0000008" */
    if (value == -1 || value == -2) return 1;
    if (value > 0 && myos_handle_get_type((int)value) == MYOS_HANDLE_TYPE_TASK) return 1;
    if (security_handle_is_kernel_sync(handle) || security_handle_is_token(handle)) return 1;
    if (wsr_is_client_handle(handle))
        return ntdll_win32srv_handle_get_inherit(handle, NULL) >= 0;
    if (value > 0 && (uintptr_t)value <= WSR_SERVER_HANDLE_MAX &&
        ntdll_win32srv_raw_handle_get_inherit((uint32_t)(uintptr_t)value,
                                              NULL) >= 0)
        return 1;
    if (console_is_handle(handle)) return 1;
    if (ntdll_job_handle_in_range(handle) || ntdll_debug_handle_in_range(handle) ||
        ntdll_transaction_handle_in_range(handle) || ntdll_keyed_event_handle_in_range(handle) ||
        ntdll_iocp_handle_in_range(handle) || ntdll_lpc_handle_in_range(handle) ||
        ntdll_wait_packet_handle_in_range(handle))
        return 1;
    if (myos_nth_section_id(handle) >= 0)   /* a section or its read-only alias - an open one: their range is wide */
    {
        myos_file_mapping_info_t section;
        return myos_query_file_mapping(myos_nth_section_id(handle), &section) >= 0;
    }
    if (ntdll_get_named_pipe_handle_info(handle, NULL, NULL, NULL) >= 0)
        return 1;
    if (ntdll_get_dir_handle_path(handle, path, sizeof(path)) >= 0)
        return 1;
    if (ntdll_get_fd_from_handle(handle) >= 0)
        return 1;
    {   /* registry keys: Get/SetSecurityInfo(SE_REGISTRY_KEY) - Google's updater adds an ACE
         * to one of its keys before it serves its COM classes and gives up when it cannot */
        extern int ntdll_myos_is_registry_handle(HANDLE h);
        if (ntdll_myos_is_registry_handle(handle)) return 1;
    }
    return 0;
}

static int is_tracked_win32srv_security_handle(HANDLE handle)
{
    uintptr_t value = (uintptr_t)handle;

    if (wsr_is_client_handle(handle))
        return ntdll_win32srv_handle_get_inherit(handle, NULL) >= 0;
    if (value > 0 && value <= WSR_SERVER_HANDLE_MAX)
        return ntdll_win32srv_raw_handle_get_inherit((uint32_t)value,
                                                     NULL) >= 0;
    return 0;
}

static uint32_t win32srv_security_server_handle(HANDLE handle)
{
    return wsr_is_client_handle(handle) ? wsr_srv_from_handle(handle) :
           (uint32_t)(uintptr_t)handle;
}

static handle_security_entry_t *handle_security_find(HANDLE handle)
{
    handle = (HANDLE)myos_nth_canon(handle);   /* tag bits (A4 step 3) */
    size_t capacity = ntdll_myos_slot_table_capacity(&handle_security_slots);

    for (size_t i = 0; i < capacity; ++i)
    {
        handle_security_entry_t *entry = handle_security_slot((int)i);
        if (entry && entry->active && entry->handle == handle)
            return entry;
    }
    return NULL;
}

/* one thread at a time takes a place or gives one back (two took the same one, 2026-12-23) */
static volatile long handle_security_lock;
static void handle_security_lock_take(void) { while (__sync_lock_test_and_set(&handle_security_lock, 1)) myos_task_yield(); }
static void handle_security_lock_drop(void) { __sync_lock_release(&handle_security_lock); }

static handle_security_entry_t *handle_security_get(HANDLE handle)
{
    handle = (HANDLE)myos_nth_canon(handle);   /* tag bits (A4 step 3) */
    handle_security_entry_t *entry = handle_security_find(handle);

    if (entry) return entry;
    handle_security_lock_take();
    entry = handle_security_find(handle);
    for (int i = 0; !entry; ++i)
    {
        handle_security_entry_t *slot = handle_security_slot(i);
        if (!slot)
        {
            if (!handle_security_ensure_slot(i)) break;
            slot = handle_security_slot(i);
            if (!slot) break;
        }
        if (slot->active) continue;
        memset(slot, 0, sizeof(*slot));
        slot->handle = handle;
        __sync_synchronize();
        slot->active = 1;
        entry = slot;
    }
    handle_security_lock_drop();
    return entry;
}

static void handle_security_release_entry(handle_security_entry_t *entry)
{
    void *sd;
    if (!entry) return;
    handle_security_lock_take();
    sd = entry->sd;
    entry->sd = NULL;
    memset(entry, 0, sizeof(*entry));
    handle_security_lock_drop();
    if (sd) RtlDeleteSecurityObject(&sd);
}

void ntdll_myos_forget_handle_security(HANDLE handle)
{
    handle_security_entry_t *entry;

    handle = normalize_security_handle(handle);
    entry = handle_security_find(handle);
    if (!entry) return;
    handle_security_release_entry(entry);
}

void ntdll_myos_copy_handle_security(HANDLE source, HANDLE dest)
{
    source = (HANDLE)myos_nth_canon(source);   /* tag bits (A4 step 3) */
    dest = (HANDLE)myos_nth_canon(dest);   /* tag bits (A4 step 3) */
    handle_security_entry_t *src_entry;
    handle_security_entry_t *dst_entry;
    void *dup_sd = NULL;

    source = normalize_security_handle(source);
    dest = normalize_security_handle(dest);
    src_entry = handle_security_find(source);
    if (!src_entry || !src_entry->sd)
    {
        ntdll_myos_forget_handle_security(dest);
        return;
    }

    if (RtlSetSecurityObject(BASIC_SECURITY_INFORMATION_MASK, src_entry->sd, &dup_sd, NULL, NULL) != STATUS_SUCCESS)
        return;

    dst_entry = handle_security_get(dest);
    if (!dst_entry)
    {
        RtlDeleteSecurityObject(&dup_sd);
        return;
    }

    if (dst_entry->sd)
    {
        void *old_sd = dst_entry->sd;
        RtlDeleteSecurityObject(&old_sd);
    }
    dst_entry->handle = dest;
    dst_entry->sd = dup_sd;
}

static NTSTATUS ntdll_myos_query_winobj_server_security(
    HANDLE handle, ULONG info, void *security_descriptor, ULONG length,
    ULONG *return_length, int *handled)
{
    uint8_t raw_sd[WSR_WINOBJ_SECURITY_MAX];
    uint32_t needed = 0;
    uint32_t copied = 0;
    uint32_t srv_status = WSR_STATUS_FAILED;

    if (handled) *handled = 0;
    if (!is_tracked_win32srv_security_handle(handle))
        return STATUS_INVALID_HANDLE;

    uint32_t server_handle = win32srv_security_server_handle(handle);
    if (handled) *handled = WSR_WINOBJ_HANDLE_IN_RANGE(server_handle);
    if (win32srv_winobj_security_get(server_handle,
                                     info,
                                     raw_sd, sizeof(raw_sd),
                                     &needed, &copied, &srv_status) < 0)
        return STATUS_UNSUCCESSFUL;

    if (srv_status == WSR_STATUS_OBJECT_NAME_NOT_FOUND && WSR_WINOBJ_HANDLE_IN_RANGE(server_handle))
    {
        /* The server found the object (a window station or desktop) but it has no explicit descriptor. */
        static const uint8_t empty_sd[20] = {1, 0, 0, 0x80};
        return RtlQuerySecurityObject((void *)empty_sd, info, security_descriptor, length, return_length);
    }
    if (srv_status == WSR_STATUS_OBJECT_NAME_NOT_FOUND || srv_status == WSR_STATUS_INVALID)
        return (NTSTATUS)srv_status;

    if (handled) *handled = 1;
    if (srv_status != WSR_STATUS_SUCCESS)
    {
        if (return_length && srv_status == WSR_STATUS_BUFFER_TOO_SMALL)
            *return_length = needed;
        return (NTSTATUS)srv_status;
    }
    if (!needed || copied < needed)
    {
        if (return_length) *return_length = needed;
        return STATUS_BUFFER_TOO_SMALL;
    }

    /* The server already selected mandatory ACEs for LABEL queries. */
    if (info & LABEL_SECURITY_INFORMATION) info |= SACL_SECURITY_INFORMATION;
    return RtlQuerySecurityObject(raw_sd, info, security_descriptor, length,
                                  return_length);
}

static NTSTATUS ntdll_myos_set_winobj_server_security(
    HANDLE handle, ULONG mask, void *security_descriptor, int *handled)
{
    uint8_t relative_sd[WSR_WINOBJ_SECURITY_MAX];
    ULONG size = 0;
    uint32_t srv_status = WSR_STATUS_FAILED;
    ULONG fields = mask;

    *handled = 0;
    if (!is_tracked_win32srv_security_handle(handle)) return STATUS_INVALID_HANDLE;
    if (fields & LABEL_SECURITY_INFORMATION) fields |= SACL_SECURITY_INFORMATION;
    NTSTATUS status = RtlQuerySecurityObject(security_descriptor, fields, relative_sd,
                                             sizeof(relative_sd), &size);
    if (NT_SUCCESS(status)) {
        if (win32srv_winobj_security_set(win32srv_security_server_handle(handle), mask,
                                         relative_sd, size, &srv_status) < 0)
            status = STATUS_UNSUCCESSFUL;
        else status = (NTSTATUS)srv_status;
    }
    /* Other types of Wine server handles still have a process-local descriptor.
     * An unhandled mandatory label must never fall back to that representation. */
    *handled = WSR_WINOBJ_HANDLE_IN_RANGE(win32srv_security_server_handle(handle)) ||
               status != STATUS_INVALID_HANDLE || (mask & LABEL_SECURITY_INFORMATION);
    return status;
}

NTSTATUS ntdll_myos_set_handle_security(HANDLE handle, ULONG info, void *security_descriptor);
NTSTATUS ntdll_myos_query_handle_security(HANDLE handle, ULONG info,
                                          void *security_descriptor, ULONG length,
                                          ULONG *return_length)
{
    handle_security_entry_t *entry;
    SECURITY_DESCRIPTOR_MIN abs_sd;
    int server_handled = 0;
    NTSTATUS server_status;

    handle = normalize_security_handle(handle);
    if (!is_valid_security_handle(handle)) return STATUS_INVALID_HANDLE;
    if (is_tracked_win32srv_security_handle(handle))
    {
        server_status = ntdll_myos_query_winobj_server_security(
            handle, info, security_descriptor, length, return_length,
            &server_handled);
        if (server_handled)
            return server_status;
    }

    if ((info & LABEL_SECURITY_INFORMATION) && object_has_label(handle))
        return query_security_with_label(handle, info, security_descriptor, length, return_length);

    entry = handle_security_find(handle);
    if (entry && entry->sd)
        return RtlQuerySecurityObject(entry->sd, info, security_descriptor, length, return_length);

    {
        /* a file or directory: the descriptor stored on the volume (NTFS $Secure) */
        char path[780];
        if (ntdll_get_file_handle_path(handle, path, sizeof(path)) >= 0 ||
            ntdll_get_dir_handle_path(handle, path, sizeof(path)) >= 0)
        {
            int n = myos_file_get_security(path, NULL, 0);
            PEB_MIN *peb = RtlGetCurrentPeb();
            HANDLE heap = peb ? peb->ProcessHeap : NULL;
            void *file_sd = (n >= 20 && heap) ? RtlAllocateHeap(heap, 0, (SIZE_T)n) : NULL;
            if (file_sd)
            {
                NTSTATUS st = myos_file_get_security(path, file_sd, (uint32_t)n) == n
                    ? RtlQuerySecurityObject(file_sd, info, security_descriptor, length, return_length)
                    : STATUS_UNSUCCESSFUL;
                RtlFreeHeap(heap, 0, file_sd);
                if (st != STATUS_UNSUCCESSFUL) return st;
            }
        }
    }

    {
        /* a registry key nobody gave a descriptor yet: Windows' default for HKLM keys (owner
         * Administrators, group SYSTEM, DACL SYSTEM + Administrators full, Users read; container
         * inherit).  A descriptor without a DACL makes ATL's AtlGetDacl fail with last error 0. */
        extern int ntdll_myos_is_registry_handle(HANDLE h);
        static const unsigned char reg_default_sd[124] = {
            1, 0, 0x04, 0x80,  20, 0, 0, 0,  36, 0, 0, 0,  0, 0, 0, 0,  48, 0, 0, 0,
            1, 2, 0, 0, 0, 0, 0, 5,  32, 0, 0, 0,  0x20, 0x02, 0, 0,          /* S-1-5-32-544 */
            1, 1, 0, 0, 0, 0, 0, 5,  18, 0, 0, 0,                             /* S-1-5-18 */
            2, 0, 76, 0, 3, 0, 0, 0,
            0, 2, 20, 0,  0x3f, 0x00, 0x0f, 0x00,  1, 1, 0, 0, 0, 0, 0, 5,  18, 0, 0, 0,
            0, 2, 24, 0,  0x3f, 0x00, 0x0f, 0x00,  1, 2, 0, 0, 0, 0, 0, 5,  32, 0, 0, 0,  0x20, 0x02, 0, 0,
            0, 2, 24, 0,  0x19, 0x00, 0x02, 0x00,  1, 2, 0, 0, 0, 0, 0, 5,  32, 0, 0, 0,  0x21, 0x02, 0, 0,
        };
        /* a key of an account belongs to it: the account, SYSTEM and Administrators full, RESTRICTED read; objects and containers inherit */
        static const unsigned char reg_account_sd[] = {
            1, 0, 0x04, 0x80,  20, 0, 0, 0,  48, 0, 0, 0,  0, 0, 0, 0,  60, 0, 0, 0,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,      /* the account (at 20) */
            1, 1, 0, 0, 0, 0, 0, 5,  18, 0, 0, 0,                                                   /* S-1-5-18 */
            2, 0, 108, 0, 4, 0, 0, 0,
            0, 3, 36, 0,  0x3f, 0x00, 0x0f, 0x00,
            0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,      /* the account (at 76) */
            0, 3, 20, 0,  0x3f, 0x00, 0x0f, 0x00,  1, 1, 0, 0, 0, 0, 0, 5,  18, 0, 0, 0,
            0, 3, 24, 0,  0x3f, 0x00, 0x0f, 0x00,  1, 2, 0, 0, 0, 0, 0, 5,  32, 0, 0, 0,  0x20, 0x02, 0, 0,
            0, 3, 20, 0,  0x19, 0x00, 0x02, 0x00,  1, 1, 0, 0, 0, 0, 0, 5,  12, 0, 0, 0,
        };
        extern int ntdll_myos_registry_account(HANDLE h, unsigned char sid[28]);
        unsigned char sd[sizeof(reg_account_sd)];

        _Static_assert(sizeof(reg_account_sd) == 168, "the parts of the descriptor");
        if (ntdll_myos_registry_account(handle, sd + 20)) {
            unsigned char who[28];
            memcpy(who, sd + 20, 28);
            memcpy(sd, reg_account_sd, sizeof(sd));
            memcpy(sd + 20, who, 28);
            memcpy(sd + 76, who, 28);
            return RtlQuerySecurityObject(sd, info, security_descriptor, length, return_length);
        }
        if (ntdll_myos_is_registry_handle(handle))
            return RtlQuerySecurityObject((void *)reg_default_sd, info, security_descriptor,
                                          length, return_length);
    }

    {
        /* A named pipe (either end): owned by the account of the process that serves it, with the
         * access list a pipe gets by default - owner, SYSTEM and Administrators full, Everyone read.
         * A client checks that way that it reached a server of its own account before it trusts it
         * (.NET's PipeOptions.CurrentUserOnly, Visual Studio's ServiceHub: the descriptor used to be
         * empty, so the client closed the connection at once).  The owner is asked from the kernel:
         * the serving process's token user.  Without access to that process: no owner (the check fails). */
        extern int ntdll_get_named_pipe_handle_info(HANDLE handle, int *endpoint_id, ULONG *read_mode, ULONG *completion_mode);
        extern int myos_npipe_peer_pid(int npipe_id, int which);
        int endpoint = -1;
        if (ntdll_get_named_pipe_handle_info(handle, &endpoint, NULL, NULL) == 0)
        {
            static const unsigned char sid_system[12]  = { 1, 1, 0, 0, 0, 0, 0, 5,  18, 0, 0, 0 };
            static const unsigned char sid_admins[16]  = { 1, 2, 0, 0, 0, 0, 0, 5,  32, 0, 0, 0,  0x20, 0x02, 0, 0 };
            static const unsigned char sid_users[16]   = { 1, 2, 0, 0, 0, 0, 0, 5,  32, 0, 0, 0,  0x21, 0x02, 0, 0 };
            static const unsigned char sid_world[12]   = { 1, 1, 0, 0, 0, 0, 0, 1,  0, 0, 0, 0 };
            unsigned char sd[512], owner[80];
            ULONG owner_len = 0, pos = 20, acl_pos, acl_len;
            int spid = myos_npipe_peer_pid(endpoint, 1), tok;
            uint32_t user = 0;

            if (spid > 0 && (tok = myos_token_open_process((uint32_t)spid)) >= 0 &&
                myos_token_get_user(tok, &user, sizeof(user)) >= 0 && nt_sid_size_from_myos_sid(user) <= sizeof(owner))
            {
                owner_len = nt_sid_from_myos_sid(user, (SID *)owner);
            }
            memset(sd, 0, sizeof(sd));
            sd[0] = 1;                                   /* revision */
            sd[2] = 0x04; sd[3] = 0x80;                  /* SE_DACL_PRESENT | SE_SELF_RELATIVE */
            if (owner_len) { *(ULONG *)(sd + 4) = pos; memcpy(sd + pos, owner, owner_len); pos += owner_len; }
            *(ULONG *)(sd + 8) = pos; memcpy(sd + pos, sid_users, sizeof(sid_users)); pos += sizeof(sid_users);
            acl_pos = pos;
            *(ULONG *)(sd + 16) = acl_pos;
            pos += 8;
#define PIPE_ACE(sid_ptr, sid_len, mask) do { \
                sd[pos] = 0; sd[pos + 1] = 0; *(USHORT *)(sd + pos + 2) = (USHORT)(8 + (sid_len)); \
                *(ULONG *)(sd + pos + 4) = (mask); memcpy(sd + pos + 8, (sid_ptr), (sid_len)); \
                pos += 8 + (sid_len); sd[acl_pos + 4]++; } while (0)
            if (owner_len) PIPE_ACE(owner, owner_len, 0x001F01FF);
            PIPE_ACE(sid_system, sizeof(sid_system), 0x001F01FF);
            PIPE_ACE(sid_admins, sizeof(sid_admins), 0x001F01FF);
            PIPE_ACE(sid_world, sizeof(sid_world), 0x00120089);
#undef PIPE_ACE
            acl_len = pos - acl_pos;
            sd[acl_pos] = 2;                             /* ACL_REVISION */
            *(USHORT *)(sd + acl_pos + 2) = (USHORT)acl_len;
            return RtlQuerySecurityObject(sd, info, security_descriptor, length, return_length);
        }
    }

    {   /* (events live at WIN32SRV) */
        unsigned char def_sd[420];
        if (default_object_sd(def_sd, sizeof(def_sd), handle))
            return RtlQuerySecurityObject(def_sd, info, security_descriptor, length, return_length);
    }

    memset(&abs_sd, 0, sizeof(abs_sd));
    if (RtlCreateSecurityDescriptor(&abs_sd, SECURITY_DESCRIPTOR_REVISION) != STATUS_SUCCESS)
        return STATUS_UNSUCCESSFUL;
    return RtlQuerySecurityObject(&abs_sd, info, security_descriptor, length, return_length);
}

/* The descriptor a creator passes in its OBJECT_ATTRIBUTES (CreateMutex / CreateSemaphore with
 * SECURITY_ATTRIBUTES.lpSecurityDescriptor): kept with the handle, so a later query returns it.
 * Kept per handle of this process - another process that opens the object by name sees the default. */
void ntdll_myos_apply_creation_security(HANDLE handle, void *security_descriptor)
{
    const unsigned char *sd = (const unsigned char *)security_descriptor;
    ULONG info = 0;
    USHORT control;
    int has_owner, has_group;

    if (!sd || !handle || sd[0] != 1) return;
    control = *(const USHORT *)(sd + 2);
    if (control & 0x8000)       /* self-relative: offsets */
    {
        has_owner = *(const ULONG *)(sd + 4) != 0;
        has_group = *(const ULONG *)(sd + 8) != 0;
    }
    else                        /* absolute: pointers */
    {
        has_owner = *(void * const *)(sd + sizeof(void *)) != NULL;
        has_group = *(void * const *)(sd + 2 * sizeof(void *)) != NULL;
    }
    if (has_owner) info |= OWNER_SECURITY_INFORMATION;
    if (has_group) info |= GROUP_SECURITY_INFORMATION;
    if (control & 0x0004) info |= DACL_SECURITY_INFORMATION;     /* SE_DACL_PRESENT */
    if (info) ntdll_myos_set_handle_security(handle, info, security_descriptor);
}

NTSTATUS ntdll_myos_set_handle_security(HANDLE handle, ULONG info, void *security_descriptor)
{
    handle = (HANDLE)myos_nth_canon(handle);   /* tag bits (A4 step 3) */
    handle_security_entry_t *entry;
    void *updated_sd = NULL;
    NTSTATUS status;
    ULONG mask = info & BASIC_SECURITY_INFORMATION_MASK;
    int server_handled = 0;

    if (!security_descriptor) return STATUS_INVALID_PARAMETER;
    handle = normalize_security_handle(handle);
    if (!is_valid_security_handle(handle)) return STATUS_INVALID_HANDLE;
    if ((info & LABEL_SECURITY_INFORMATION) && object_has_label(handle)) {
        status = set_security_label(handle, security_descriptor);
        if (!NT_SUCCESS(status) || !(mask &= ~SACL_SECURITY_INFORMATION)) return status;
        info &= ~LABEL_SECURITY_INFORMATION;
    }
    if (info & LABEL_SECURITY_INFORMATION) {
        if (!is_tracked_win32srv_security_handle(handle)) return STATUS_NOT_SUPPORTED;
        return ntdll_myos_set_winobj_server_security(handle, mask | LABEL_SECURITY_INFORMATION,
                                                     security_descriptor, &server_handled);
    }
    if (!mask) return STATUS_INVALID_PARAMETER;
    {
        /* a file or directory: stored on the volume (NTFS $Secure) */
        char path[780];
        if (ntdll_get_file_handle_path(handle, path, sizeof(path)) >= 0 ||
            ntdll_get_dir_handle_path(handle, path, sizeof(path)) >= 0)
        {
            const SECURITY_DESCRIPTOR_MIN *in = (const SECURITY_DESCRIPTOR_MIN *)security_descriptor;
            PEB_MIN *peb = RtlGetCurrentPeb();
            HANDLE heap = peb ? peb->ProcessHeap : NULL;
            void *rel = NULL;
            DWORD len = 0;
            int r = -1;
            extern int ntdll_file_hold_times(HANDLE h, int on);
            int held = ntdll_file_hold_times(handle, 1);          /* times the program holds still */
            if (in->Control & 0x8000)
            {
                /* self-relative already: its length is the end of its furthest part */
                const uint8_t *s = (const uint8_t *)security_descriptor;
                len = 20;
                for (int k = 0; k < 4; k++)
                {
                    DWORD off = *(const DWORD *)(s + 4 + 4 * k);
                    if (!off) continue;
                    DWORD l = k < 2 ? 8 + 4u * s[off + 1] : (DWORD)(s[off + 2] | (s[off + 3] << 8));
                    if (off + l > len) len = off + l;
                }
                r = myos_file_set_security(path, s, len, mask);
            }
            else if (heap && RtlMakeSelfRelativeSD((void *)security_descriptor, NULL, &len) == STATUS_BUFFER_TOO_SMALL &&
                     (rel = RtlAllocateHeap(heap, 0, len)) &&
                     RtlMakeSelfRelativeSD((void *)security_descriptor, rel, &len) == STATUS_SUCCESS)
                r = myos_file_set_security(path, rel, len, mask);
            if (held) ntdll_file_hold_times(handle, 0);
            if (rel) RtlFreeHeap(heap, 0, rel);
            if (r == 0) return STATUS_SUCCESS;
            if (r == -3) return STATUS_ACCESS_DENIED;
            if (r == -4) return (NTSTATUS)0xC000005A;       /* STATUS_INVALID_OWNER: not one of the caller's SIDs */
            if (r == -1) return STATUS_INVALID_SECURITY_DESCR;
            /* -2: the volume keeps no descriptors: remember it per handle as before */
        }
    }
    if (is_tracked_win32srv_security_handle(handle))
    {
        status = ntdll_myos_set_winobj_server_security(handle, mask,
                                                       security_descriptor,
                                                       &server_handled);
        if (server_handled)
            return status;
    }

    entry = handle_security_get(handle);
    if (!entry) return STATUS_NO_MEMORY;

    {   /* the first change: the parts nobody names stay what they are by default */
        unsigned char def_sd[420];
        updated_sd = entry->sd;
        if (!updated_sd && default_object_sd(def_sd, sizeof(def_sd), handle)) updated_sd = def_sd;
        status = RtlSetSecurityObject(mask, security_descriptor, &updated_sd, NULL, NULL);
        if (!NT_SUCCESS(status) || updated_sd == (void *)def_sd) return NT_SUCCESS(status) ? STATUS_NO_MEMORY : status;
    }

    if (updated_sd != entry->sd && entry->sd)
    {
        void *old_sd = entry->sd;
        RtlDeleteSecurityObject(&old_sd);
    }
    entry->handle = handle;
    entry->sd = updated_sd;
    return STATUS_SUCCESS;
}

static ULONG sid_size_from_count(UCHAR count)
{
    return 8u + (ULONG)count * sizeof(ULONG);
}

/* Number of sub-authorities of the NT SID that represents a MyOS SID. */
static UCHAR nt_sid_count_from_myos_sid(uint32_t myos_sid)
{
    switch (myos_sid)
    {
    case MYOS_SID_EVERYONE:
    case MYOS_SID_SYSTEM:
        return 1;
    case MYOS_SID_ADMIN:
    case MYOS_SID_USERS:
        return 2;
    default:
    {
        /* accounts (S-1-5-21-<machine>-RID) and registered foreign SIDs
         * come from the kernel's SID table */
        unsigned char bin[68];
        int len = myos_sid_lookup(myos_sid, bin, sizeof(bin));
        return (len >= 8 && bin[1] <= 15) ? bin[1] : 4;
    }
    }
}

/* Size in bytes of the NT SID for a MyOS SID (no buffer needed). */
static ULONG nt_sid_size_from_myos_sid(uint32_t myos_sid)
{
    return sid_size_from_count(nt_sid_count_from_myos_sid(myos_sid));
}

/* Writes the NT SID for myos_sid into sid, which must have room for
 * nt_sid_size_from_myos_sid(myos_sid) bytes -- and NOT more: callers point
 * this at the tail of a caller-provided TOKEN_USER / TOKEN_OWNER / TOKEN_GROUPS
 * buffer that was sized with exactly that length.  This used to
 * memset(sid, 0, sizeof(*sid)) (24 bytes) first, which for a 1- or
 * 2-subauthority SID wrote 8-12 bytes past the caller's buffer.  Firefox
 * (mozglue) queries TokenUser into a 28-byte malloc block; the overflow
 * zeroed the first 8 bytes of the next jemalloc chunk, which in content
 * processes was the IPC::Message attached-handle nsTArray header (length and
 * capacity) -> "IPDL protocol error: File handle not found in message". */
static ULONG nt_sid_from_myos_sid(uint32_t myos_sid, SID *sid)
{
    UCHAR count = nt_sid_count_from_myos_sid(myos_sid);
    ULONG size = sid_size_from_count(count);

    memset(sid, 0, size);
    sid->Revision = 1;
    sid->SubAuthorityCount = count;

    switch (myos_sid)
    {
    case MYOS_SID_EVERYONE:
        sid->IdentifierAuthority[5] = 1;
        sid->SubAuthority[0] = 0;
        break;
    case MYOS_SID_SYSTEM:
        sid->IdentifierAuthority[5] = 5;
        sid->SubAuthority[0] = 18;
        break;
    case MYOS_SID_ADMIN:
        sid->IdentifierAuthority[5] = 5;
        sid->SubAuthority[0] = 32;
        sid->SubAuthority[1] = 544;
        break;
    case MYOS_SID_USERS:
        sid->IdentifierAuthority[5] = 5;
        sid->SubAuthority[0] = 32;
        sid->SubAuthority[1] = 545;
        break;
    default:
    {
        unsigned char bin[68];
        int len = myos_sid_lookup(myos_sid, bin, sizeof(bin));
        if (len == (int)size) { memcpy(sid, bin, size); break; }
        sid->IdentifierAuthority[5] = 5;
        sid->SubAuthority[0] = 21;
        sid->SubAuthority[1] = 0;
        sid->SubAuthority[2] = 0;
        sid->SubAuthority[3] = 1000 + myos_sid;
        break;
    }
    }

    return size;
}

static ULONG privilege_count_from_mask(uint32_t mask)
{
    ULONG count = 0;
    unsigned int i;

    for (i = 0; i < sizeof(privilege_map) / sizeof(privilege_map[0]); i++)
        if (mask & privilege_map[i].myos_mask) count++;
    return count;
}

static uint32_t privilege_mask_from_luid(const LUID *luid)
{
    unsigned int i;
    if (!luid || luid->HighPart != 0) return 0;
    for (i = 0; i < sizeof(privilege_map) / sizeof(privilege_map[0]); i++)
        if (privilege_map[i].luid_low == luid->LowPart) return privilege_map[i].myos_mask;
    return 0;
}

static void privilege_entries_from_mask(LUID_AND_ATTRIBUTES *dst, uint32_t present_mask, uint32_t enabled_mask)
{
    unsigned int i;
    ULONG out = 0;

    for (i = 0; i < sizeof(privilege_map) / sizeof(privilege_map[0]); i++)
    {
        ULONG attrs;
        if (!(present_mask & privilege_map[i].myos_mask)) continue;
        attrs = 0;
        if (enabled_mask & privilege_map[i].myos_mask)
            attrs = SE_PRIVILEGE_ENABLED | SE_PRIVILEGE_ENABLED_BY_DEFAULT;
        dst[out].Luid.LowPart = privilege_map[i].luid_low;
        dst[out].Luid.HighPart = 0;
        dst[out].Attributes = attrs;
        out++;
    }
}

static ULONG nt_sid_length_from_ptr(const void *sid_ptr)
{
    const SID_HEADER_MIN *sid = (const SID_HEADER_MIN *)sid_ptr;

    if (!sid || sid->Revision != 1) return 0;
    if (sid->SubAuthorityCount > 15) return 0;
    return 8u + (ULONG)sid->SubAuthorityCount * sizeof(ULONG);
}

static ULONG acl_length_from_ptr(const ACL_MIN *acl)
{
    if (!acl) return 0;
    if (acl->AclSize < sizeof(*acl)) return 0;
    return acl->AclSize;
}

static int sid_matches_well_known(const SID_HEADER_MIN *sid, UCHAR authority,
                                  const ULONG *subauths, UCHAR count)
{
    UCHAR i;

    if (!sid || sid->Revision != 1 || sid->SubAuthorityCount != count) return 0;
    if (sid->IdentifierAuthority[0] || sid->IdentifierAuthority[1] ||
        sid->IdentifierAuthority[2] || sid->IdentifierAuthority[3] ||
        sid->IdentifierAuthority[4] || sid->IdentifierAuthority[5] != authority)
        return 0;

    for (i = 0; i < count; i++)
        if (sid->SubAuthority[i] != subauths[i]) return 0;
    return 1;
}

static uint32_t sid_hash_to_myos_sid(const SID_HEADER_MIN *sid, ULONG sid_len)
{
    const unsigned char *bytes = (const unsigned char *)sid;
    uint32_t hash = 2166136261u;
    ULONG i;

    for (i = 0; i < sid_len; i++)
    {
        hash ^= bytes[i];
        hash *= 16777619u;
    }
    if (hash < 0x1000u) hash += 0x1000u;
    return hash | 0x40000000u;
}

static int myos_sid_from_nt_sid(const void *sid_ptr, uint32_t *myos_sid)
{
    const SID_HEADER_MIN *sid = (const SID_HEADER_MIN *)sid_ptr;
    static const ULONG everyone[] = { 0 };
    static const ULONG system_sid[] = { 18 };
    static const ULONG admins[] = { 32, 544 };
    static const ULONG users[] = { 32, 545 };
    ULONG sid_len;

    if (!sid || !myos_sid) return -1;
    sid_len = nt_sid_length_from_ptr(sid);
    if (!sid_len) return -1;

    if (sid_matches_well_known(sid, 1, everyone, 1))
        *myos_sid = MYOS_SID_EVERYONE;
    else if (sid_matches_well_known(sid, 5, system_sid, 1))
        *myos_sid = MYOS_SID_SYSTEM;
    else if (sid_matches_well_known(sid, 5, admins, 2))
        *myos_sid = MYOS_SID_ADMIN;
    else if (sid_matches_well_known(sid, 5, users, 2))
        *myos_sid = MYOS_SID_USERS;
    else
    {
        /* the kernel's SID table: accounts, the old S-1-5-21-0-0-0-(1000+id)
         * form, everything else registered once */
        uint32_t id = myos_sid_register(sid, sid_len);
        *myos_sid = id ? id : sid_hash_to_myos_sid(sid, sid_len);
    }
    return 0;
}

static NTSTATUS copy_sid_blob(unsigned char *dst, ULONG *dst_len, const void *src_sid)
{
    ULONG sid_len;

    if (!dst || !dst_len || !src_sid) return STATUS_INVALID_PARAMETER;
    sid_len = nt_sid_length_from_ptr(src_sid);
    if (!sid_len || sid_len > MAX_APPCONTAINER_SID_BYTES) return STATUS_INVALID_PARAMETER;

    memcpy(dst, src_sid, sid_len);
    *dst_len = sid_len;
    return STATUS_SUCCESS;
}

static void token_metadata_clear(int token_id)
{
    token_metadata_t *meta = token_metadata_slot(token_id);
    if (!meta) return;
    token_metadata_reset_storage(meta);
}

static int token_metadata_fetch_kernel_groups(int token_id, token_metadata_t *meta)
{
    int group_count;

    if (!meta) return -1;
    if (!token_metadata_ensure_myos_group_capacity(meta, TOKEN_GROUP_INITIAL_SLOTS))
        return -1;
    for (;;)
    {
        group_count = myos_token_get_groups(token_id, meta->myos_groups,
                                            (uint32_t)((size_t)meta->myos_group_capacity *
                                                       sizeof(meta->myos_groups[0])));
        if (group_count < 0) return -1;
        if (group_count < meta->myos_group_capacity)
        {
            meta->myos_group_count = group_count;
            return group_count;
        }
        if (!token_metadata_ensure_myos_group_capacity(meta, meta->myos_group_capacity * 2))
            return -1;
    }
}

static uint32_t *token_fetch_groups_alloc(int token_id, int *count_out)
{
    int capacity = TOKEN_GROUP_INITIAL_SLOTS;
    uint32_t *groups;
    int count;

    if (count_out) *count_out = 0;
    for (;;)
    {
        groups = (uint32_t *)ntdll_myos_zalloc((size_t)capacity * sizeof(*groups));
        if (!groups) return NULL;
        count = myos_token_get_groups(token_id, groups, (uint32_t)((size_t)capacity * sizeof(*groups)));
        if (count < 0)
        {
            myos_free(groups);
            return NULL;
        }
        if (count < capacity)
        {
            if (count_out) *count_out = count;
            return groups;
        }
        myos_free(groups);
        if (capacity > 0x40000000) return NULL;
        capacity *= 2;
    }
}

static int token_metadata_refresh_kernel_state(int token_id, token_metadata_t *meta)
{
    int group_count;

    if (!meta) return -1;
    if (myos_token_get_user(token_id, &meta->myos_user_sid, sizeof(meta->myos_user_sid)) < 0)
        return -1;
    if (myos_token_get_privileges(token_id, &meta->myos_present_privileges, NULL) < 0)
        return -1;

    group_count = token_metadata_fetch_kernel_groups(token_id, meta);
    if (group_count < 0) return -1;
    meta->myos_group_count = group_count;
    return 0;
}

static int token_metadata_matches_kernel(int token_id, const token_metadata_t *meta)
{
    uint32_t user_sid = 0;
    uint32_t present = 0;
    uint32_t *groups = NULL;
    int group_capacity = TOKEN_GROUP_INITIAL_SLOTS;
    int group_count;
    int ret = 0;

    if (!meta || !meta->active) return 0;
    if (myos_token_get_user(token_id, &user_sid, sizeof(user_sid)) < 0) return 0;
    if (myos_token_get_privileges(token_id, &present, NULL) < 0) return 0;
    for (;;)
    {
        groups = (uint32_t *)ntdll_myos_zalloc((size_t)group_capacity * sizeof(*groups));
        if (!groups) return 0;
        group_count = myos_token_get_groups(token_id, groups,
                                            (uint32_t)((size_t)group_capacity * sizeof(*groups)));
        if (group_count < 0)
        {
            myos_free(groups);
            return 0;
        }
        if (group_count < group_capacity) break;
        myos_free(groups);
        groups = NULL;
        if (group_capacity > 0x40000000) return 0;
        group_capacity *= 2;
    }

    ret = (user_sid == meta->myos_user_sid &&
           present == meta->myos_present_privileges &&
           group_count == meta->myos_group_count &&
           (!group_count ||
            memcmp(groups, meta->myos_groups, (size_t)group_count * sizeof(groups[0])) == 0));
    myos_free(groups);
    return ret;
}

static token_metadata_t *token_metadata_lookup(int token_id)
{
    token_metadata_t *meta;

    meta = token_metadata_slot(token_id);
    if (!meta) return NULL;
    if (!meta->active) return NULL;
    if (!token_metadata_matches_kernel(token_id, meta))
    {
        token_metadata_clear(token_id);
        return NULL;
    }
    return meta;
}

static ULONG native_group_attributes(const SID *sid)
{
    /* The native token stores the SID, including the S-1-5-5-X-Y session
     * identity. Groups created with explicit NT attributes keep those. */
    static const unsigned char nt_authority[6] = {0, 0, 0, 0, 0, 5};
    ULONG attributes = 7; /* mandatory, enabled by default, enabled */
    if (sid->SubAuthorityCount == 3 && !memcmp(sid->IdentifierAuthority, nt_authority, 6) &&
        sid->SubAuthority[0] == 5)
        attributes |= SE_GROUP_LOGON_ID;
    return attributes;
}

static NTSTATUS token_metadata_seed_from_kernel(int token_id, token_metadata_t *meta)
{
    uint32_t user_sid = MYOS_SID_SYSTEM;
    uint32_t *groups;
    int group_count = 0;
    int i;

    if (!meta) return STATUS_INVALID_PARAMETER;
    token_metadata_reset_storage(meta);
    meta->active = 1;

    if (myos_token_get_user(token_id, &user_sid, sizeof(user_sid)) < 0)
    {
        token_metadata_clear(token_id);
        return STATUS_INVALID_HANDLE;
    }

    meta->user_sid_len = nt_sid_from_myos_sid(user_sid, (SID *)meta->user_sid);
    memcpy(meta->owner_sid, meta->user_sid, meta->user_sid_len);
    meta->owner_sid_len = meta->user_sid_len;
    meta->primary_group_sid_len = nt_sid_from_myos_sid(MYOS_SID_USERS, (SID *)meta->primary_group_sid);

    if (token_metadata_refresh_kernel_state(token_id, meta) < 0)
    {
        token_metadata_clear(token_id);
        return STATUS_INVALID_HANDLE;
    }
    group_count = meta->myos_group_count;
    groups = meta->myos_groups;

    meta->group_count = (ULONG)group_count;
    if (!token_metadata_ensure_group_capacity(meta, meta->group_count))
    {
        token_metadata_clear(token_id);
        return STATUS_NO_MEMORY;
    }
    for (i = 0; i < group_count; i++)
    {
        meta->groups[i].sid_len = nt_sid_from_myos_sid(groups[i], (SID *)meta->groups[i].sid);
        meta->groups[i].attributes = native_group_attributes((SID *)meta->groups[i].sid);
    }

    memset(&meta->source, 0, sizeof(meta->source));
    memcpy(meta->source.SourceName, "MyOS", 4);
    meta->source.SourceIdentifier.LowPart = (ULONG)token_id;
    meta->auth_id.LowPart = (ULONG)token_id;
    meta->origin.LowPart = (ULONG)token_id;

    return STATUS_SUCCESS;
}

static token_metadata_t *token_metadata_get_or_seed(int token_id)
{
    token_metadata_t *meta = token_metadata_lookup(token_id);

    if (meta) return meta;
    if (!token_metadata_ensure_slot(token_id)) return NULL;
    meta = token_metadata_slot(token_id);
    if (!meta) return NULL;
    if (!NT_SUCCESS(token_metadata_seed_from_kernel(token_id, meta)))
        return NULL;
    return meta;
}

static NTSTATUS token_metadata_copy_duplicate(int source_token_id, int dup_token_id)
{
    token_metadata_t *src = token_metadata_lookup(source_token_id);
    token_metadata_t *dst;

    if (!token_metadata_ensure_slot(dup_token_id)) return STATUS_NO_MEMORY;
    dst = token_metadata_slot(dup_token_id);
    if (!dst) return STATUS_NO_MEMORY;
    if (!src)
    {
        token_metadata_clear(dup_token_id);
        return STATUS_SUCCESS;
    }

    token_metadata_reset_storage(dst);
    dst->active = 1;
    dst->user_sid_len = src->user_sid_len;
    dst->user_attributes = src->user_attributes;
    memcpy(dst->user_sid, src->user_sid, sizeof(dst->user_sid));
    dst->owner_sid_len = src->owner_sid_len;
    memcpy(dst->owner_sid, src->owner_sid, sizeof(dst->owner_sid));
    dst->primary_group_sid_len = src->primary_group_sid_len;
    memcpy(dst->primary_group_sid, src->primary_group_sid, sizeof(dst->primary_group_sid));
    dst->group_count = src->group_count;
    if (!token_metadata_ensure_group_capacity(dst, src->group_count))
    {
        token_metadata_clear(dup_token_id);
        return STATUS_NO_MEMORY;
    }
    if (src->group_count)
        memcpy(dst->groups, src->groups, src->group_count * sizeof(dst->groups[0]));
    dst->default_dacl_len = src->default_dacl_len;
    dst->default_dacl_null = src->default_dacl_null;
    if (src->default_dacl_len)
    {
        if (!token_metadata_ensure_dacl_capacity(dst, src->default_dacl_len))
        {
            token_metadata_clear(dup_token_id);
            return STATUS_NO_MEMORY;
        }
        memcpy(dst->default_dacl, src->default_dacl, src->default_dacl_len);
    }
    dst->source = src->source;
    dst->auth_id = src->auth_id;
    dst->expiration_time = src->expiration_time;
    dst->origin = src->origin;
    if (token_metadata_refresh_kernel_state(dup_token_id, dst) < 0)
    {
        token_metadata_clear(dup_token_id);
        return STATUS_INVALID_HANDLE;
    }
    return STATUS_SUCCESS;
}

static uint32_t privilege_present_mask_from_token_privileges(const TOKEN_PRIVILEGES *privs)
{
    ULONG i;
    uint32_t mask = 0;

    if (!privs) return 0;
    for (i = 0; i < privs->PrivilegeCount; i++)
        mask |= privilege_mask_from_luid(&privs->Privileges[i].Luid);
    return mask;
}

static uint32_t privilege_enabled_mask_from_token_privileges(const TOKEN_PRIVILEGES *privs)
{
    ULONG i;
    uint32_t mask = 0;

    if (!privs) return 0;
    for (i = 0; i < privs->PrivilegeCount; i++)
    {
        uint32_t bit = privilege_mask_from_luid(&privs->Privileges[i].Luid);
        if (bit && (privs->Privileges[i].Attributes & SE_PRIVILEGE_ENABLED))
            mask |= bit;
    }
    return mask;
}

static NTSTATUS token_metadata_store_created_token(
    int token_id,
    const LUID *authentication_id,
    const LARGE_INTEGER_MIN *expiration_time,
    const TOKEN_USER *user,
    const TOKEN_GROUPS *groups,
    const TOKEN_OWNER *owner,
    const TOKEN_PRIMARY_GROUP *primary_group,
    const TOKEN_DEFAULT_DACL *default_dacl,
    const TOKEN_SOURCE_MIN *source)
{
    token_metadata_t *meta;
    NTSTATUS status;
    ULONG i;

    if (token_id < 0 || !user || !user->User.Sid || !groups)
        return STATUS_INVALID_PARAMETER;
    if (!token_metadata_ensure_slot(token_id)) return STATUS_NO_MEMORY;

    meta = token_metadata_slot(token_id);
    if (!meta) return STATUS_NO_MEMORY;
    token_metadata_reset_storage(meta);
    meta->active = 1;

    status = copy_sid_blob(meta->user_sid, &meta->user_sid_len, user->User.Sid);
    if (!NT_SUCCESS(status))
    {
        token_metadata_clear(token_id);
        return status;
    }
    meta->user_attributes = user->User.Attributes;

    meta->group_count = groups->GroupCount;
    if (!token_metadata_ensure_group_capacity(meta, meta->group_count))
    {
        token_metadata_clear(token_id);
        return STATUS_NO_MEMORY;
    }
    for (i = 0; i < groups->GroupCount; i++)
    {
        if (!groups->Groups[i].Sid)
        {
            token_metadata_clear(token_id);
            return STATUS_INVALID_PARAMETER;
        }
        status = copy_sid_blob(meta->groups[i].sid, &meta->groups[i].sid_len, groups->Groups[i].Sid);
        if (!NT_SUCCESS(status))
        {
            token_metadata_clear(token_id);
            return status;
        }
        meta->groups[i].attributes = groups->Groups[i].Attributes;
    }

    if (owner && owner->Owner)
        status = copy_sid_blob(meta->owner_sid, &meta->owner_sid_len, owner->Owner);
    else
    {
        memcpy(meta->owner_sid, meta->user_sid, meta->user_sid_len);
        meta->owner_sid_len = meta->user_sid_len;
        status = STATUS_SUCCESS;
    }
    if (!NT_SUCCESS(status))
    {
        token_metadata_clear(token_id);
        return status;
    }

    if (primary_group && primary_group->PrimaryGroup)
        status = copy_sid_blob(meta->primary_group_sid, &meta->primary_group_sid_len,
                               primary_group->PrimaryGroup);
    else if (groups->GroupCount > 0)
    {
        memcpy(meta->primary_group_sid, meta->groups[0].sid, meta->groups[0].sid_len);
        meta->primary_group_sid_len = meta->groups[0].sid_len;
        status = STATUS_SUCCESS;
    }
    else
        status = copy_sid_blob(meta->primary_group_sid, &meta->primary_group_sid_len, user->User.Sid);
    if (!NT_SUCCESS(status))
    {
        token_metadata_clear(token_id);
        return status;
    }

    if (default_dacl && default_dacl->DefaultDacl)
    {
        ULONG acl_len = acl_length_from_ptr(default_dacl->DefaultDacl);
        if (!acl_len)
        {
            token_metadata_clear(token_id);
            return STATUS_INVALID_PARAMETER;
        }
        if (!token_metadata_ensure_dacl_capacity(meta, acl_len))
        {
            token_metadata_clear(token_id);
            return STATUS_NO_MEMORY;
        }
        memcpy(meta->default_dacl, default_dacl->DefaultDacl, acl_len);
        meta->default_dacl_len = acl_len;
    }

    if (source) meta->source = *source;
    else
    {
        memset(&meta->source, 0, sizeof(meta->source));
        memcpy(meta->source.SourceName, "MyOS", 4);
        meta->source.SourceIdentifier.LowPart = (ULONG)token_id;
    }

    if (authentication_id) meta->auth_id = *authentication_id;
    if (expiration_time) meta->expiration_time = *expiration_time;
    meta->origin = meta->auth_id;

    if (token_metadata_refresh_kernel_state(token_id, meta) < 0)
    {
        token_metadata_clear(token_id);
        return STATUS_INVALID_HANDLE;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS token_query_lowbox_flags(int token_id, PVOID info, ULONG len,
                                         PULONG retlen, int want_restrictions)
{
    int sid_len = 0;
    int restricted = 0;
    int rc;

    rc = myos_token_get_appcontainer(token_id, NULL, 0, &sid_len, &restricted);
    if (rc < 0) return STATUS_INVALID_HANDLE;
    return token_query_basic_ulong(want_restrictions ? (restricted ? 1u : 0u)
                                                     : (sid_len > 0 ? 1u : 0u),
                                   info, len, retlen);
}

static NTSTATUS token_query_appcontainer_sid(int token_id, PVOID info, ULONG len, PULONG retlen)
{
    TOKEN_APPCONTAINER_INFORMATION *app = (TOKEN_APPCONTAINER_INFORMATION *)info;
    int sid_len = 0;
    int restricted = 0;
    ULONG needed;
    int rc;
    void *sid_copy;

    rc = myos_token_get_appcontainer(token_id, NULL, 0, &sid_len, &restricted);
    if (rc < 0) return STATUS_INVALID_HANDLE;

    needed = sizeof(*app) + (sid_len > 0 ? (ULONG)sid_len : 0u);
    if (retlen) *retlen = needed;
    if (len < needed) return STATUS_BUFFER_TOO_SMALL;

    if (sid_len <= 0)
    {
        app->TokenAppContainer = NULL;
        return STATUS_SUCCESS;
    }

    sid_copy = (char *)info + sizeof(*app);
    rc = myos_token_get_appcontainer(token_id, sid_copy, sid_len, &sid_len, &restricted);
    if (rc <= 0) return STATUS_INVALID_HANDLE;

    app->TokenAppContainer = (PSID)sid_copy;
    return STATUS_SUCCESS;
}

static NTSTATUS duplicate_token_with_lowbox(int source_token_id, int effective_only,
                                            int token_type, int impersonation_level,
                                            HANDLE *new_token_handle)
{
    int dup_id;
    int sid_len = 0;
    int restricted = 0;
    unsigned char app_sid[MAX_APPCONTAINER_SID_BYTES];
    NTSTATUS status;
    int rc;

    dup_id = myos_token_duplicate(source_token_id, effective_only, token_type, impersonation_level);
    if (dup_id < 0) return STATUS_UNSUCCESSFUL;

    status = token_metadata_copy_duplicate(source_token_id, dup_id);
    if (!NT_SUCCESS(status))
    {
        myos_token_close(dup_id);
        return status;
    }

    rc = myos_token_get_appcontainer(source_token_id, app_sid, sizeof(app_sid), &sid_len, &restricted);
    if (rc > 0 && sid_len > 0)
    {
        if (myos_token_set_appcontainer(dup_id, app_sid, sid_len, restricted) < 0)
        {
            myos_token_close(dup_id);
            return STATUS_UNSUCCESSFUL;
        }
    }

    status = wrap_token_handle(dup_id, new_token_handle);
    myos_token_close(dup_id);
    return status;
}

NTSTATUS ntdll_myos_token_handle_to_id(HANDLE token_handle, int *token_id)
{
    intptr_t h = (intptr_t)token_handle;
    int id = -1;

    if (!token_id) return STATUS_INVALID_PARAMETER;

    if (h == CURRENT_PROCESS_TOKEN_PSEUDO_VALUE)
        id = myos_token_open_process((uint32_t)myos_get_pid());
    else if (h == CURRENT_THREAD_TOKEN_PSEUDO_VALUE)
        id = myos_token_open_thread((uint32_t)myos_thread_self());
    else if (h == CURRENT_EFFECTIVE_TOKEN_PSEUDO_VALUE)
    {
        id = myos_token_open_thread((uint32_t)myos_thread_self());
        if (id < 0) id = myos_token_open_process((uint32_t)myos_get_pid());
    }
    else if (h > 0 && myos_handle_get_type((int)h) == MYOS_HANDLE_TYPE_TOKEN)
        id = myos_handle_get_id((int)h);

    if (id < 0)
    {
        if (h == CURRENT_PROCESS_TOKEN_PSEUDO_VALUE ||
            h == CURRENT_THREAD_TOKEN_PSEUDO_VALUE ||
            h == CURRENT_EFFECTIVE_TOKEN_PSEUDO_VALUE)
            return STATUS_NO_TOKEN;
        return STATUS_INVALID_HANDLE;
    }

    *token_id = id;
    return STATUS_SUCCESS;
}

static NTSTATUS wrap_token_handle(int token_id, HANDLE *token_handle)
{
    int wrapped;

    if (!token_handle) return STATUS_INVALID_PARAMETER;
    wrapped = myos_handle_wrap(MYOS_HANDLE_TYPE_TOKEN, token_id);
    if (wrapped < 0) return STATUS_INSUFFICIENT_RESOURCES;
    *token_handle = (HANDLE)(intptr_t)wrapped;
    return STATUS_SUCCESS;
}

/* WTSQueryUserToken (Wine patch 0141, wtsapi32): a primary token of the user signed in to that session */
NTSTATUS __stdcall __myos_session_user_token(ULONG session, HANDLE *token_handle)
{
    if (token_handle) *token_handle = 0;
    int id = myos_session_ctl(3, session, 0);
    NTSTATUS status;

    if (!token_handle) return STATUS_INVALID_PARAMETER;
    if (id < 0) return session == 1 ? STATUS_PRIVILEGE_NOT_HELD : STATUS_NO_TOKEN;
    status = wrap_token_handle(id, token_handle);
    if (!NT_SUCCESS(status)) myos_token_close(id);
    return status;
}

/* LookupAccountSidW (Wine patch 0142, advapi32): the name of an account of this machine */
unsigned char __stdcall __myos_account_name(const void *sid, WCHAR *name, ULONG chars)
{
    const unsigned char *s = (const unsigned char *)sid;
    uint32_t id, info;
    char n[128];

    if (!s || !name || !chars || s[0] != 1 || s[1] > 15) return FALSE;
    id = myos_sid_register(sid, 8 + 4 * (uint32_t)s[1]);
    if ((id & 0xE0000000u) != 0x20000000u) return FALSE;              /* 0x20000000 + RID = an account of this machine */
    for (int i = 0; myos_user_enum(i, n, sizeof(n), &info) == 0; i++)
    {
        ULONG k = 0;
        if ((info & 0x0FFFFFFFu) != (id & 0x0FFFFFFFu)) continue;
        for (; n[k] && k + 1 < chars; k++) name[k] = (unsigned char)n[k];
        name[k] = 0;
        return k > 0;
    }
    return FALSE;
}

static int process_handle_to_pid(HANDLE handle)
{
    intptr_t v = (intptr_t)handle;
    if (v == -1 || v == 0) return (int)myos_get_pid();
    if (v > 0 && myos_handle_get_type((int)v) == MYOS_HANDLE_TYPE_TASK)
        return myos_handle_get_id((int)v);
    return (v > 0) ? (int)v : 0;
}

static int thread_handle_to_tid(HANDLE handle)
{
    intptr_t v = (intptr_t)handle;
    int tid = 0;

    if (v == -2 || v == -1 || v == 0) {
        tid = myos_thread_self();
        return tid > 0 ? tid : (int)myos_get_pid();
    }
    if (ntdll_myos_resolve_thread_handle(handle, &tid)) return tid;
    if (v > 0 && myos_handle_get_type((int)v) == MYOS_HANDLE_TYPE_TASK)
        return myos_handle_get_id((int)v);
    return (v > 0) ? (int)v : 0;
}

static ULONG token_query_user_or_group(uint32_t myos_sid, PVOID info, ULONG len,
                                       PULONG retlen, int primary_group)
{
    ULONG sid_len;
    ULONG needed;
    SID *sid;

    sid_len = nt_sid_size_from_myos_sid(myos_sid);
    needed = primary_group ? sizeof(TOKEN_PRIMARY_GROUP) + sid_len
                           : sizeof(TOKEN_OWNER) + sid_len;
    if (retlen) *retlen = needed;
    if (len < needed) return STATUS_BUFFER_TOO_SMALL;

    sid = (SID *)((char *)info + (primary_group ? sizeof(TOKEN_PRIMARY_GROUP) : sizeof(TOKEN_OWNER)));
    nt_sid_from_myos_sid(myos_sid, sid);
    if (primary_group) ((TOKEN_PRIMARY_GROUP *)info)->PrimaryGroup = sid;
    else ((TOKEN_OWNER *)info)->Owner = sid;
    return STATUS_SUCCESS;
}

static NTSTATUS token_query_user(int token_id, PVOID info, ULONG len, PULONG retlen)
{
    token_metadata_t *meta = token_metadata_lookup(token_id);
    ULONG sid_len;
    ULONG needed;
    TOKEN_USER *user = (TOKEN_USER *)info;
    SID *sid;
    uint32_t myos_sid = 0;

    uint32_t denied[9];
    int nd = myos_token_policy_sids(token_id, 0, denied, 9);
    if (nd < 0 || myos_token_get_user(token_id, &myos_sid, sizeof(myos_sid)) < 0)
        return STATUS_INVALID_HANDLE;
    int deny_only = 0;
    for (int i = 0; i < nd; ++i)
        if (denied[i] == myos_sid) deny_only = 1;
    if (meta && meta->user_sid_len)
    {
        sid_len = meta->user_sid_len;
        needed = sizeof(TOKEN_USER) + sid_len;
        if (retlen) *retlen = needed;
        if (len < needed) return STATUS_BUFFER_TOO_SMALL;

        sid = (SID *)((char *)info + sizeof(TOKEN_USER));
        memcpy(sid, meta->user_sid, sid_len);
        user->User.Sid = sid;
        user->User.Attributes = deny_only ? 0x10 : meta->user_attributes;
        return STATUS_SUCCESS;
    }

    sid_len = nt_sid_size_from_myos_sid(myos_sid);
    needed = sizeof(TOKEN_USER) + sid_len;
    if (retlen) *retlen = needed;
    if (len < needed) return STATUS_BUFFER_TOO_SMALL;

    sid = (SID *)((char *)info + sizeof(TOKEN_USER));
    nt_sid_from_myos_sid(myos_sid, sid);
    user->User.Sid = sid;
    user->User.Attributes = deny_only ? 0x10 : 0;
    return STATUS_SUCCESS;
}

/* The SIDs follow the Groups[] array.  The array starts at offset 8 on a 64-bit
 * system (GroupCount + padding), not at sizeof(ULONG): with 4 the first SID
 * began inside the last array element, and storing that element wiped the
 * SID's sub-authority count - the first group (Administrators) read as "S-1-5". */
#define TG_HEAD ((ULONG)(ULONG_PTR)&((TOKEN_GROUPS *)0)->Groups[0])
static NTSTATUS token_query_groups(int token_id, int restricted, PVOID info, ULONG len, PULONG retlen)
{
    token_metadata_t *meta = token_metadata_lookup(token_id);
    uint32_t *groups;
    int count;
    ULONG needed;
    ULONG i;
    char *cursor;
    TOKEN_GROUPS *tg = (TOKEN_GROUPS *)info;

    uint32_t extra[16];
    int extra_count = myos_token_policy_sids(token_id, restricted ? 1 : 0, extra, 16);
    if (extra_count < 0) return STATUS_INVALID_HANDLE;
    if (!restricted && !extra_count && meta)
    {
        needed = TG_HEAD + meta->group_count * sizeof(SID_AND_ATTRIBUTES);
        for (i = 0; i < meta->group_count; i++) needed += meta->groups[i].sid_len;
        if (retlen) *retlen = needed;
        if (len < needed) return STATUS_BUFFER_TOO_SMALL;

        tg->GroupCount = meta->group_count;
        cursor = (char *)info + TG_HEAD + meta->group_count * sizeof(SID_AND_ATTRIBUTES);
        for (i = 0; i < meta->group_count; i++)
        {
            SID *sid = (SID *)cursor;
            memcpy(sid, meta->groups[i].sid, meta->groups[i].sid_len);
            tg->Groups[i].Sid = sid;
            tg->Groups[i].Attributes = meta->groups[i].attributes;
            cursor += meta->groups[i].sid_len;
        }
        return STATUS_SUCCESS;
    }

    groups = token_fetch_groups_alloc(token_id, &count);
    if (!groups) return STATUS_INVALID_HANDLE;

    if (restricted) count = 0;
    /* A disabled user SID is reported in TokenUser, not a second time in TokenGroups. */
    uint32_t user = 0;
    if (!restricted && myos_token_get_user(token_id, &user, sizeof(user)) == 0) {
        for (int j = 0; j < extra_count; j++)
            if (extra[j] == user) { extra[j] = extra[--extra_count]; break; }
    }
    needed = TG_HEAD + (ULONG)(count + extra_count) * sizeof(SID_AND_ATTRIBUTES);
    for (int j = 0; j < extra_count; j++) needed += nt_sid_size_from_myos_sid(extra[j]);
    for (i = 0; i < (ULONG)count; i++) needed += nt_sid_size_from_myos_sid(groups[i]);
    if (retlen) *retlen = needed;
    if (len < needed)
    {
        myos_free(groups);
        return STATUS_BUFFER_TOO_SMALL;
    }

    tg->GroupCount = (ULONG)(count + extra_count);
    cursor = (char *)info + TG_HEAD + tg->GroupCount * sizeof(SID_AND_ATTRIBUTES);
    for (i = 0; i < (ULONG)count; i++)
    {
        SID *sid = (SID *)cursor;
        ULONG sid_len = nt_sid_from_myos_sid(groups[i], sid);
        tg->Groups[i].Sid = sid;
        /* the groups of a logon token are in force: SE_GROUP_MANDATORY |
         * ENABLED_BY_DEFAULT | ENABLED.  With 0 here CheckTokenMembership /
         * IsUserAnAdmin said "not an administrator" and installers that test it
         * (Everything) refused to run. */
        tg->Groups[i].Attributes = native_group_attributes(sid);
        cursor += sid_len;
    }
    for (int j = 0; j < extra_count; j++) {
        SID_AND_ATTRIBUTES *g = &tg->Groups[count + j];
        g->Sid = (SID *)cursor;
        g->Attributes = restricted ? 7 : 0x10; /* SE_GROUP_USE_FOR_DENY_ONLY */
        cursor += nt_sid_from_myos_sid(extra[j], g->Sid);
    }
    myos_free(groups);
    return STATUS_SUCCESS;
}

/* A token can have no logon SID. The Windows sandbox broker treats NOT_FOUND
 * as "no session ACE to revoke" while building the restricted default DACL. */
static NTSTATUS token_query_logon_sid(int token_id, PVOID info, ULONG len, PULONG retlen)
{
    ULONG size = 0;
    NTSTATUS status = token_query_groups(token_id, 0, NULL, 0, &size);
    if (retlen) *retlen = 0;
    if (status != STATUS_BUFFER_TOO_SMALL) return status;
    TOKEN_GROUPS *groups = ntdll_myos_zalloc(size);
    if (!groups) return STATUS_NO_MEMORY;
    status = token_query_groups(token_id, 0, groups, size, NULL);
    if (NT_SUCCESS(status)) {
        status = STATUS_NOT_FOUND;
        for (ULONG i = 0; i < groups->GroupCount; ++i) {
            const SID_AND_ATTRIBUTES *g = &groups->Groups[i];
            if ((g->Attributes & SE_GROUP_LOGON_ID) != SE_GROUP_LOGON_ID) continue;
            ULONG sid_len = nt_sid_length_from_ptr(g->Sid);
            ULONG needed = TG_HEAD + sizeof(*g) + sid_len;
            if (retlen) *retlen = needed;
            status = STATUS_BUFFER_TOO_SMALL;
            if (len >= needed) {
                TOKEN_GROUPS *result = info;
                status = STATUS_ACCESS_VIOLATION;
                if (!result) break;
                result->GroupCount = 1;
                result->Groups[0].Sid = (SID *)(result->Groups + 1);
                result->Groups[0].Attributes = g->Attributes;
                memcpy(result->Groups[0].Sid, g->Sid, sid_len);
                status = STATUS_SUCCESS;
            }
            break;
        }
    }
    myos_free(groups);
    return status;
}

static NTSTATUS token_query_privileges(int token_id, PVOID info, ULONG len, PULONG retlen)
{
    uint32_t present = 0, enabled = 0;
    ULONG count;
    ULONG needed;
    TOKEN_PRIVILEGES *tp = (TOKEN_PRIVILEGES *)info;

    if (myos_token_get_privileges(token_id, &present, &enabled) < 0)
        return STATUS_INVALID_HANDLE;

    count = privilege_count_from_mask(present);
    /* Windows returns at least sizeof(TOKEN_PRIVILEGES), even after the last
     * privilege has been removed from the token. */
    needed = sizeof(*tp) + (count > 1 ? (count - 1) * sizeof(tp->Privileges[0]) : 0);
    if (retlen) *retlen = needed;
    if (len < needed) return STATUS_BUFFER_TOO_SMALL;

    tp->PrivilegeCount = count;
    if (count) privilege_entries_from_mask(tp->Privileges, present, enabled);
    else memset(tp->Privileges, 0, sizeof(tp->Privileges));
    return STATUS_SUCCESS;
}

static NTSTATUS token_query_basic_ulong(ULONG value, PVOID info, ULONG len, PULONG retlen)
{
    if (retlen) *retlen = sizeof(ULONG);
    if (len < sizeof(ULONG)) return STATUS_BUFFER_TOO_SMALL;
    *(ULONG *)info = value;
    return STATUS_SUCCESS;
}

static NTSTATUS token_query_statistics(int token_id, PVOID info, ULONG len, PULONG retlen)
{
    TOKEN_STATISTICS *stats = (TOKEN_STATISTICS *)info;
    token_metadata_t *meta = token_metadata_lookup(token_id);
    uint32_t present = 0, enabled = 0;
    uint32_t *groups;
    int group_count;
    int token_type = TokenPrimary;
    int imp_level = TOKEN_IMP_LEVEL_IMPERSONATION;

    if (retlen) *retlen = sizeof(*stats);
    if (len < sizeof(*stats)) return STATUS_BUFFER_TOO_SMALL;
    if (myos_token_get_privileges(token_id, &present, &enabled) < 0) return STATUS_INVALID_HANDLE;
    if (myos_token_get_meta(token_id, &token_type, &imp_level) < 0) return STATUS_INVALID_HANDLE;

    groups = token_fetch_groups_alloc(token_id, &group_count);
    if (!groups) group_count = 0;

    memset(stats, 0, sizeof(*stats));
    stats->TokenId.LowPart = (ULONG)token_id;
    stats->ModifiedId.LowPart = (ULONG)token_id;
    if (meta)
    {
        stats->AuthenticationId = meta->auth_id;
        stats->ExpirationTime = meta->expiration_time;
        stats->GroupCount = meta->group_count;
    }
    stats->TokenType = (ULONG)token_type;
    stats->ImpersonationLevel = (ULONG)imp_level;
    if (!meta) stats->GroupCount = (ULONG)group_count;
    stats->PrivilegeCount = privilege_count_from_mask(present);
    if (groups) myos_free(groups);
    return STATUS_SUCCESS;
}

/* Writes exactly sid_size_from_count(1) bytes (12): token_query_integrity_level points this at the tail
 * of the caller's buffer, sized with that length.  It used to memset(sizeof(*sid)) - 24 bytes, this
 * file's SID has room for four sub-authorities - and wrote 12 bytes past every TokenIntegrityLevel
 * answer (the same bug nt_sid_from_myos_sid had): Chromium asks for its integrity level into a malloc
 * block of the reported 28 bytes, the overflow hit PartitionAlloc's in-slot BackupRefPtr count behind
 * it and the next free() ended the process in PartitionAlloc's integrity CHECK - VS Code's main process
 * on the Surface (2026-11-24), every Chromium/Electron process that queries its integrity level. */
static ULONG nt_integrity_sid_from_rid(ULONG rid, SID *sid)
{
    memset(sid, 0, sid_size_from_count(1));
    sid->Revision = 1;
    sid->IdentifierAuthority[5] = 16;
    sid->SubAuthorityCount = 1;
    sid->SubAuthority[0] = rid;
    return sid_size_from_count(sid->SubAuthorityCount);
}

static NTSTATUS token_query_source(int token_id, PVOID info, ULONG len, PULONG retlen)
{
    TOKEN_SOURCE_MIN *source = (TOKEN_SOURCE_MIN *)info;
    token_metadata_t *meta = token_metadata_lookup(token_id);

    if (retlen) *retlen = sizeof(*source);
    if (len < sizeof(*source)) return STATUS_BUFFER_TOO_SMALL;

    if (meta) *source = meta->source;
    else
    {
        memset(source, 0, sizeof(*source));
        memcpy(source->SourceName, "MyOS", 4);
        source->SourceIdentifier.LowPart = (ULONG)token_id;
        source->SourceIdentifier.HighPart = 0;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS token_query_origin(int token_id, PVOID info, ULONG len, PULONG retlen)
{
    TOKEN_ORIGIN *origin = (TOKEN_ORIGIN *)info;
    token_metadata_t *meta = token_metadata_lookup(token_id);

    if (retlen) *retlen = sizeof(*origin);
    if (len < sizeof(*origin)) return STATUS_BUFFER_TOO_SMALL;

    memset(origin, 0, sizeof(*origin));
    if (meta) origin->OriginatingLogonSession = meta->origin;
    else
    {
        origin->OriginatingLogonSession.LowPart = (ULONG)token_id;
        origin->OriginatingLogonSession.HighPart = 0;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS token_query_owner_or_primary(int token_id, uint32_t fallback_myos_sid,
                                             PVOID info, ULONG len, PULONG retlen,
                                             int primary_group)
{
    token_metadata_t *meta = token_metadata_lookup(token_id);
    ULONG sid_len;
    ULONG needed;
    const unsigned char *sid_src;
    SID *sid;

    if (meta)
    {
        sid_len = primary_group ? meta->primary_group_sid_len : meta->owner_sid_len;
        sid_src = primary_group ? meta->primary_group_sid : meta->owner_sid;
        if (sid_len)
        {
            needed = primary_group ? sizeof(TOKEN_PRIMARY_GROUP) + sid_len
                                   : sizeof(TOKEN_OWNER) + sid_len;
            if (retlen) *retlen = needed;
            if (len < needed) return STATUS_BUFFER_TOO_SMALL;

            sid = (SID *)((char *)info + (primary_group ? sizeof(TOKEN_PRIMARY_GROUP)
                                                        : sizeof(TOKEN_OWNER)));
            memcpy(sid, sid_src, sid_len);
            if (primary_group) ((TOKEN_PRIMARY_GROUP *)info)->PrimaryGroup = sid;
            else ((TOKEN_OWNER *)info)->Owner = sid;
            return STATUS_SUCCESS;
        }
    }
    return token_query_user_or_group(fallback_myos_sid, info, len, retlen, primary_group);
}

/* The default DACL of a token nobody gave one: what Windows gives a logon token - full access for
 * the token's owner and for SYSTEM, read + execute for the logon session's SID when the token has
 * one.  A token always has a default DACL on Windows unless a program removed it; programs copy
 * its entries without checking for "none" (Adobe Reader's sandbox broker builds the security
 * descriptor of its child from it and gave up: no sandboxed process was ever started). */
static ULONG token_builtin_default_dacl(int token_id, uint32_t owner_myos_sid, unsigned char *out, ULONG cap)
{
    unsigned char owner_buf[sizeof(TOKEN_OWNER) + MAX_APPCONTAINER_SID_BYTES];
    unsigned char logon_buf[TG_HEAD + sizeof(SID_AND_ATTRIBUTES) + MAX_APPCONTAINER_SID_BYTES];
    unsigned char system_sid[MAX_APPCONTAINER_SID_BYTES];
    const void *sids[3];
    ULONG masks[3], lens[3], count = 0, total = 8, pos = 8;

    if (NT_SUCCESS(token_query_owner_or_primary(token_id, owner_myos_sid, owner_buf, sizeof(owner_buf), NULL, 0)) &&
        ((TOKEN_OWNER *)owner_buf)->Owner)
    {
        sids[count] = ((TOKEN_OWNER *)owner_buf)->Owner; masks[count++] = 0x10000000u; /* GENERIC_ALL */
    }
    if (nt_sid_from_myos_sid(MYOS_SID_SYSTEM, (SID *)system_sid))
    {
        sids[count] = system_sid; masks[count++] = 0x10000000u;
    }
    if (NT_SUCCESS(token_query_logon_sid(token_id, logon_buf, sizeof(logon_buf), NULL)))
    {
        sids[count] = ((TOKEN_GROUPS *)logon_buf)->Groups[0].Sid; masks[count++] = 0xA0000000u; /* GENERIC_READ | _EXECUTE */
    }
    for (ULONG i = 0; i < count; ++i)
    {
        lens[i] = nt_sid_length_from_ptr(sids[i]);
        if (!lens[i]) return 0;
        total += 8 + lens[i];
    }
    if (!out) return total;
    if (cap < total) return 0;
    memset(out, 0, total);
    out[0] = 2;                                   /* ACL_REVISION */
    out[2] = (unsigned char)total; out[3] = (unsigned char)(total >> 8);
    out[4] = (unsigned char)count;
    for (ULONG i = 0; i < count; ++i)
    {
        USHORT ace_len = (USHORT)(8 + lens[i]);
        out[pos] = 0;                             /* ACCESS_ALLOWED_ACE_TYPE */
        out[pos + 2] = (unsigned char)ace_len; out[pos + 3] = (unsigned char)(ace_len >> 8);
        memcpy(out + pos + 4, &masks[i], 4);
        memcpy(out + pos + 8, sids[i], lens[i]);
        pos += ace_len;
    }
    return total;
}

static NTSTATUS token_query_default_dacl(int token_id, uint32_t owner_myos_sid, PVOID info, ULONG len, PULONG retlen)
{
    token_metadata_t *meta = token_metadata_lookup(token_id);
    TOKEN_DEFAULT_DACL *dacl = (TOKEN_DEFAULT_DACL *)info;
    ULONG needed = sizeof(*dacl);
    ULONG builtin = 0;

    if (meta && meta->default_dacl_len) needed += meta->default_dacl_len;
    else if (!(meta && meta->default_dacl_null))
    {
        builtin = token_builtin_default_dacl(token_id, owner_myos_sid, NULL, 0);
        needed += builtin;
    }
    if (retlen) *retlen = needed;
    if (len < needed) return STATUS_BUFFER_TOO_SMALL;

    if (meta && meta->default_dacl_len)
    {
        dacl->DefaultDacl = (PACL_MIN)((char *)info + sizeof(*dacl));
        memcpy(dacl->DefaultDacl, meta->default_dacl, meta->default_dacl_len);
    }
    else if (builtin && token_builtin_default_dacl(token_id, owner_myos_sid,
                                                   (unsigned char *)info + sizeof(*dacl), builtin) == builtin)
        dacl->DefaultDacl = (PACL_MIN)((char *)info + sizeof(*dacl));
    else dacl->DefaultDacl = NULL;
    return STATUS_SUCCESS;
}

static NTSTATUS token_query_integrity_level(int token_id, PVOID info, ULONG len, PULONG retlen)
{
    TOKEN_MANDATORY_LABEL *label = (TOKEN_MANDATORY_LABEL *)info;
    int rid = myos_token_integrity(token_id);
    if (rid < 0) return STATUS_INVALID_HANDLE;
    ULONG sid_len = sid_size_from_count(1);
    ULONG needed = sizeof(*label) + sid_len;
    SID *sid;

    if (retlen) *retlen = needed;
    if (len < needed) return STATUS_BUFFER_TOO_SMALL;

    sid = (SID *)((char *)info + sizeof(*label));
    nt_integrity_sid_from_rid((ULONG)rid, sid);
    label->Label.Sid = sid;
    label->Label.Attributes = SE_GROUP_INTEGRITY | SE_GROUP_INTEGRITY_ENABLED;
    return STATUS_SUCCESS;
}

static NTSTATUS token_query_mandatory_policy(PVOID info, ULONG len, PULONG retlen)
{
    TOKEN_MANDATORY_POLICY *policy = (TOKEN_MANDATORY_POLICY *)info;

    if (retlen) *retlen = sizeof(*policy);
    if (len < sizeof(*policy)) return STATUS_BUFFER_TOO_SMALL;

    policy->Policy = TOKEN_MANDATORY_POLICY_NO_WRITEUP;
    return STATUS_SUCCESS;
}

static int token_is_elevated(uint32_t present, uint32_t enabled, uint32_t user_sid)
{
    if (user_sid == MYOS_SID_SYSTEM || user_sid == MYOS_SID_ADMIN) return 1;
    return enabled != 0 || present != 0;
}

static void collect_privilege_masks(const TOKEN_PRIVILEGES *privs, uint32_t *enable_mask,
                                    uint32_t *disable_mask, uint32_t *remove_mask)
{
    ULONG i;
    *enable_mask = *disable_mask = *remove_mask = 0;
    if (!privs) return;

    for (i = 0; i < privs->PrivilegeCount; i++)
    {
        uint32_t bit = privilege_mask_from_luid(&privs->Privileges[i].Luid);
        ULONG attrs = privs->Privileges[i].Attributes;
        if (!bit) continue;
        if (attrs & SE_PRIVILEGE_REMOVED) *remove_mask |= bit;
        else if (attrs & SE_PRIVILEGE_ENABLED) *enable_mask |= bit;
        else *disable_mask |= bit;
    }
}

static ULONG build_previous_privileges(TOKEN_PRIVILEGES *out, uint32_t original_present,
                                       uint32_t original_enabled, int disable_all,
                                       const TOKEN_PRIVILEGES *requested)
{
    uint32_t prev_mask = 0;
    ULONG count;

    if (disable_all) prev_mask = original_enabled;
    else if (requested)
    {
        ULONG i;
        for (i = 0; i < requested->PrivilegeCount; i++)
        {
            uint32_t bit = privilege_mask_from_luid(&requested->Privileges[i].Luid);
            if (bit && (original_present & bit)) prev_mask |= bit;
        }
    }

    count = privilege_count_from_mask(prev_mask);
    if (!out) return sizeof(ULONG) + count * sizeof(LUID_AND_ATTRIBUTES);

    out->PrivilegeCount = count;
    privilege_entries_from_mask(out->Privileges, prev_mask, original_enabled & prev_mask);
    return sizeof(ULONG) + count * sizeof(LUID_AND_ATTRIBUTES);
}

NTSTATUS __stdcall NtOpenProcessToken(
    HANDLE ProcessHandle,
    ACCESS_MASK DesiredAccess,
    HANDLE *TokenHandle)
{
    if (TokenHandle) *TokenHandle = 0;
    int pid;
    int token_id;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtOpenProcessToken");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("TokenHandle", TokenHandle);
    DBG_END_ARGS();
    (void)DesiredAccess;

    if (!TokenHandle) return STATUS_INVALID_PARAMETER;
    pid = process_handle_to_pid(ProcessHandle);
    if (pid <= 0) return STATUS_INVALID_HANDLE;

    token_id = myos_token_open_process((uint32_t)pid);
    if (token_id < 0) return STATUS_INVALID_HANDLE;
    return wrap_token_handle(token_id, TokenHandle);
}

NTSTATUS __stdcall NtOpenProcessTokenEx(
    HANDLE ProcessHandle,
    ACCESS_MASK DesiredAccess,
    ULONG HandleAttributes,
    HANDLE *TokenHandle)
{
    if (TokenHandle) *TokenHandle = 0;
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtOpenProcessTokenEx");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_UINT("HandleAttributes", HandleAttributes);
    DBG_SEP(); DBG_ARG_HEX("TokenHandle", TokenHandle);
    DBG_END_ARGS();
    (void)HandleAttributes;
    return NtOpenProcessToken(ProcessHandle, DesiredAccess, TokenHandle);
}

NTSTATUS __stdcall NtOpenThreadToken(
    HANDLE ThreadHandle,
    ACCESS_MASK DesiredAccess,
    UCHAR OpenAsSelf,
    HANDLE *TokenHandle)
{
    if (TokenHandle) *TokenHandle = 0;
    int tid;
    int token_id;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtOpenThreadToken");
    DBG_ARG_HEX("ThreadHandle", ThreadHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_UINT("OpenAsSelf", OpenAsSelf);
    DBG_SEP(); DBG_ARG_HEX("TokenHandle", TokenHandle);
    DBG_END_ARGS();
    (void)DesiredAccess; (void)OpenAsSelf;

    if (!TokenHandle) return STATUS_INVALID_PARAMETER;
    tid = thread_handle_to_tid(ThreadHandle);
    if (tid <= 0) return STATUS_INVALID_HANDLE;

    token_id = myos_token_open_thread((uint32_t)tid);
    if (token_id < 0)
    {
        if (myos_token_open_process((uint32_t)tid) >= 0) return STATUS_NO_TOKEN;
        return STATUS_INVALID_HANDLE;
    }
    return wrap_token_handle(token_id, TokenHandle);
}

NTSTATUS __stdcall NtOpenThreadTokenEx(
    HANDLE ThreadHandle,
    ACCESS_MASK DesiredAccess,
    UCHAR OpenAsSelf,
    ULONG HandleAttributes,
    HANDLE *TokenHandle)
{
    if (TokenHandle) *TokenHandle = 0;
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtOpenThreadTokenEx");
    DBG_ARG_HEX("ThreadHandle", ThreadHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_UINT("OpenAsSelf", OpenAsSelf);
    DBG_SEP(); DBG_ARG_UINT("HandleAttributes", HandleAttributes);
    DBG_SEP(); DBG_ARG_HEX("TokenHandle", TokenHandle);
    DBG_END_ARGS();
    (void)HandleAttributes;
    return NtOpenThreadToken(ThreadHandle, DesiredAccess, OpenAsSelf, TokenHandle);
}

NTSTATUS __stdcall NtQueryInformationToken(
    HANDLE TokenHandle,
    TOKEN_INFORMATION_CLASS TokenInformationClass,
    PVOID TokenInformation,
    ULONG TokenInformationLength,
    PULONG ReturnLength)
{
    int token_id;
    NTSTATUS status;
    uint32_t user_sid = MYOS_SID_SYSTEM;
    uint32_t present = 0, enabled = 0;
    int token_type = TokenPrimary;
    int imp_level = TOKEN_IMP_LEVEL_IMPERSONATION;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtQueryInformationToken");
    DBG_ARG_HEX("TokenHandle", TokenHandle);
    DBG_SEP(); DBG_ARG_UINT("TokenInformationClass", TokenInformationClass);
    DBG_SEP(); DBG_ARG_HEX("TokenInformation", TokenInformation);
    DBG_SEP(); DBG_ARG_UINT("TokenInformationLength", TokenInformationLength);
    DBG_SEP(); DBG_ARG_HEX("ReturnLength", ReturnLength);
    DBG_END_ARGS();

    status = ntdll_myos_token_handle_to_id(TokenHandle, &token_id);
    if (!NT_SUCCESS(status)) return status;

    myos_token_get_user(token_id, &user_sid, sizeof(user_sid));
    myos_token_get_privileges(token_id, &present, &enabled);
    myos_token_get_meta(token_id, &token_type, &imp_level);

    switch ((int)TokenInformationClass)
    {
    case TokenUser:
        return token_query_user(token_id, TokenInformation, TokenInformationLength, ReturnLength);

    case 11: /* TokenRestrictedSids */
        return token_query_groups(token_id, 1, TokenInformation, TokenInformationLength, ReturnLength);
    case TokenGroups:
        return token_query_groups(token_id, 0, TokenInformation, TokenInformationLength, ReturnLength);
    case TokenLogonSid:
        return token_query_logon_sid(token_id, TokenInformation, TokenInformationLength, ReturnLength);

    case TokenPrivileges:
        return token_query_privileges(token_id, TokenInformation, TokenInformationLength, ReturnLength);

    case TokenOwner:
        return token_query_owner_or_primary(token_id, user_sid, TokenInformation,
                                            TokenInformationLength, ReturnLength, 0);

    case TokenPrimaryGroup:
        return token_query_owner_or_primary(token_id, MYOS_SID_USERS, TokenInformation,
                                            TokenInformationLength, ReturnLength, 1);

    case TokenDefaultDacl:
        return token_query_default_dacl(token_id, user_sid, TokenInformation,
                                        TokenInformationLength, ReturnLength);

    case TokenSource:
        return token_query_source(token_id, TokenInformation, TokenInformationLength, ReturnLength);

    case TokenType:
        return token_query_basic_ulong((ULONG)token_type, TokenInformation, TokenInformationLength, ReturnLength);

    case TokenImpersonationLevel:
        return token_query_basic_ulong((ULONG)imp_level, TokenInformation, TokenInformationLength, ReturnLength);

    case TokenStatistics:
        return token_query_statistics(token_id, TokenInformation, TokenInformationLength, ReturnLength);

    case TokenElevationType:
        /* "full" and "limited" are the two halves of a token split by user account control.  There is none here, as on a
         * Windows with UAC switched off: an administrator's token is elevated (below) and has no other half.  A setup that
         * saw "full" started itself again without elevation, for ever (Discord, 2026-12-23) */
        return token_query_basic_ulong(TOKEN_ELEVATION_TYPE_DEFAULT,
                                       TokenInformation, TokenInformationLength, ReturnLength);

    case TokenLinkedToken:
        if (ReturnLength) *ReturnLength = sizeof(TOKEN_LINKED_TOKEN);
        if (TokenInformationLength < sizeof(TOKEN_LINKED_TOKEN)) return STATUS_BUFFER_TOO_SMALL;
        return STATUS_NO_SUCH_LOGON_SESSION;

    case TokenElevation:
        if (ReturnLength) *ReturnLength = sizeof(TOKEN_ELEVATION);
        if (TokenInformationLength < sizeof(TOKEN_ELEVATION)) return STATUS_BUFFER_TOO_SMALL;
        ((TOKEN_ELEVATION *)TokenInformation)->TokenIsElevated =
            token_is_elevated(present, enabled, user_sid) ? 1 : 0;
        return STATUS_SUCCESS;

    case TokenSandBoxInert:
        return token_query_basic_ulong(0, TokenInformation, TokenInformationLength, ReturnLength);

    case TokenOrigin:
        return token_query_origin(token_id, TokenInformation, TokenInformationLength, ReturnLength);

    case TokenHasRestrictions:
        return token_query_lowbox_flags(token_id, TokenInformation, TokenInformationLength,
                                        ReturnLength, 1);

    case TokenVirtualizationAllowed:
        return token_query_basic_ulong(0, TokenInformation, TokenInformationLength, ReturnLength);

    case TokenVirtualizationEnabled:
        return token_query_basic_ulong(0, TokenInformation, TokenInformationLength, ReturnLength);

    case TokenIntegrityLevel:
        return token_query_integrity_level(token_id, TokenInformation, TokenInformationLength, ReturnLength);

    case TokenUIAccess:
        return token_query_basic_ulong(0, TokenInformation, TokenInformationLength, ReturnLength);

    case TokenMandatoryPolicy:
        return token_query_mandatory_policy(TokenInformation, TokenInformationLength, ReturnLength);

    case TokenIsAppContainer:
        return token_query_lowbox_flags(token_id, TokenInformation, TokenInformationLength,
                                        ReturnLength, 0);

    case TokenAppContainerSid:
        return token_query_appcontainer_sid(token_id, TokenInformation,
                                            TokenInformationLength, ReturnLength);

    case TOKEN_SESSION_ID_CLASS:
    {   /* the session the token carries itself, else the one its process is in */
        int session = myos_session_ctl(1, (uint32_t)token_id, 0);
        if (session < 0) session = myos_session_ctl(0, 0, 0);
        return token_query_basic_ulong(session > 0 ? (ULONG)session : 0, TokenInformation, TokenInformationLength, ReturnLength);
    }

    default:
        if (ReturnLength) *ReturnLength = 0;
        return STATUS_NOT_IMPLEMENTED;
    }
}

NTSTATUS __stdcall NtSetInformationToken(
    HANDLE TokenHandle,
    TOKEN_INFORMATION_CLASS TokenInformationClass,
    PVOID TokenInformation,
    ULONG TokenInformationLength)
{
    int token_id;
    NTSTATUS status;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtSetInformationToken");
    DBG_ARG_HEX("TokenHandle", TokenHandle);
    DBG_SEP(); DBG_ARG_UINT("TokenInformationClass", TokenInformationClass);
    DBG_SEP(); DBG_ARG_HEX("TokenInformation", TokenInformation);
    DBG_SEP(); DBG_ARG_UINT("TokenInformationLength", TokenInformationLength);
    DBG_END_ARGS();

    status = ntdll_myos_token_handle_to_id(TokenHandle, &token_id);
    if (!NT_SUCCESS(status)) return status;

    switch ((int)TokenInformationClass)
    {
    case TokenIntegrityLevel: {
        TOKEN_MANDATORY_LABEL *label = (TOKEN_MANDATORY_LABEL *)TokenInformation;
        static const unsigned char authority[6] = {0,0,0,0,0,16};
        if (!label || TokenInformationLength < sizeof(*label)) return STATUS_INFO_LENGTH_MISMATCH;
        SID *sid = (SID *)label->Label.Sid;
        if (!sid || sid->Revision != 1 || sid->SubAuthorityCount != 1 ||
            memcmp(sid->IdentifierAuthority, authority, sizeof(authority))) return STATUS_INVALID_PARAMETER;
        return myos_token_lower_integrity(token_id, (int)sid->SubAuthority[0]) == 0 ?
               STATUS_SUCCESS : STATUS_ACCESS_DENIED;
    }
    case TokenDefaultDacl:
    {
        TOKEN_DEFAULT_DACL *dacl = (TOKEN_DEFAULT_DACL *)TokenInformation;
        token_metadata_t *meta;

        if (TokenInformationLength < sizeof(TOKEN_DEFAULT_DACL)) return STATUS_INFO_LENGTH_MISMATCH;
        meta = token_metadata_get_or_seed(token_id);
        if (!meta) return STATUS_INVALID_HANDLE;
        meta->default_dacl_len = 0;
        meta->default_dacl_null = !(dacl && dacl->DefaultDacl);
        if (dacl && dacl->DefaultDacl)
        {
            ULONG acl_len = acl_length_from_ptr(dacl->DefaultDacl);
            if (!acl_len) return STATUS_INVALID_PARAMETER;
            /* the buffer is grown on demand and may not exist yet: the MSYS2 runtime (Git Bash) sets
             * the token's default DACL at every start, and the copy went to address 0 - which was
             * the process's TEB while page 0 was mapped (gs:[0x30] read garbage afterwards) */
            if (!token_metadata_ensure_dacl_capacity(meta, acl_len)) return STATUS_NO_MEMORY;
            memcpy(meta->default_dacl, dacl->DefaultDacl, acl_len);
            meta->default_dacl_len = acl_len;
        }
        return STATUS_SUCCESS;
    }
    case TokenOwner:
    {
        TOKEN_OWNER *owner = (TOKEN_OWNER *)TokenInformation;
        token_metadata_t *meta;

        if (TokenInformationLength < sizeof(TOKEN_OWNER)) return STATUS_INFO_LENGTH_MISMATCH;
        if (!owner || !owner->Owner) return STATUS_INVALID_PARAMETER;
        meta = token_metadata_get_or_seed(token_id);
        if (!meta) return STATUS_INVALID_HANDLE;
        return copy_sid_blob(meta->owner_sid, &meta->owner_sid_len, owner->Owner);
    }
    case TokenPrimaryGroup:
    {
        TOKEN_PRIMARY_GROUP *primary = (TOKEN_PRIMARY_GROUP *)TokenInformation;
        token_metadata_t *meta;

        if (TokenInformationLength < sizeof(TOKEN_PRIMARY_GROUP)) return STATUS_INFO_LENGTH_MISMATCH;
        if (!primary || !primary->PrimaryGroup) return STATUS_INVALID_PARAMETER;
        meta = token_metadata_get_or_seed(token_id);
        if (!meta) return STATUS_INVALID_HANDLE;
        return copy_sid_blob(meta->primary_group_sid, &meta->primary_group_sid_len,
                             primary->PrimaryGroup);
    }
    case TokenSessionId:
        if (TokenInformationLength < sizeof(ULONG) || !TokenInformation) return STATUS_INFO_LENGTH_MISMATCH;
        return myos_session_ctl(2, (uint32_t)token_id, *(ULONG *)TokenInformation) == 0 ?
               STATUS_SUCCESS : STATUS_PRIVILEGE_NOT_HELD;
    default:
        (void)TokenInformation;
        return STATUS_NOT_IMPLEMENTED;
    }
}

NTSTATUS __stdcall NtAdjustPrivilegesToken(
    HANDLE TokenHandle,
    UCHAR DisableAllPrivileges,
    PVOID NewState,
    ULONG BufferLength,
    PVOID PreviousState,
    PULONG ReturnLength)
{
    int token_id;
    uint32_t prev_present = 0, prev_enabled = 0;
    uint32_t enable_mask = 0, disable_mask = 0, remove_mask = 0;
    const TOKEN_PRIVILEGES *requested = (const TOKEN_PRIVILEGES *)NewState;
    ULONG previous_needed;
    NTSTATUS status = STATUS_SUCCESS;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtAdjustPrivilegesToken");
    DBG_ARG_HEX("TokenHandle", TokenHandle);
    DBG_SEP(); DBG_ARG_UINT("DisableAllPrivileges", DisableAllPrivileges);
    DBG_SEP(); DBG_ARG_HEX("NewState", NewState);
    DBG_SEP(); DBG_ARG_UINT("BufferLength", BufferLength);
    DBG_SEP(); DBG_ARG_HEX("PreviousState", PreviousState);
    DBG_SEP(); DBG_ARG_HEX("ReturnLength", ReturnLength);
    DBG_END_ARGS();

    status = ntdll_myos_token_handle_to_id(TokenHandle, &token_id);
    if (!NT_SUCCESS(status)) return status;
    if (!DisableAllPrivileges && !requested) return STATUS_INVALID_PARAMETER;
    if (myos_token_get_privileges(token_id, &prev_present, &prev_enabled) < 0)
        return STATUS_INVALID_HANDLE;

    if (!DisableAllPrivileges)
        collect_privilege_masks(requested, &enable_mask, &disable_mask, &remove_mask);

    previous_needed = build_previous_privileges(NULL, prev_present, prev_enabled,
                                                DisableAllPrivileges ? 1 : 0, requested);
    if (ReturnLength) *ReturnLength = previous_needed;
    if (PreviousState && BufferLength < previous_needed) return STATUS_BUFFER_TOO_SMALL;

    if (PreviousState)
        build_previous_privileges((TOKEN_PRIVILEGES *)PreviousState, prev_present, prev_enabled,
                                  DisableAllPrivileges ? 1 : 0, requested);

    if (((enable_mask | disable_mask | remove_mask) & ~prev_present) != 0)
        status = STATUS_NOT_ALL_ASSIGNED;

    if (myos_token_adjust_privileges(token_id, DisableAllPrivileges ? 1 : 0,
                                     enable_mask, disable_mask, remove_mask,
                                     NULL, NULL) < 0)
        return STATUS_INVALID_HANDLE;
    return status;
}

NTSTATUS __stdcall NtDuplicateToken(
    HANDLE ExistingTokenHandle,
    ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes,
    UCHAR EffectiveOnly,
    ULONG TokenType,
    HANDLE *NewTokenHandle)
{
    if (NewTokenHandle) *NewTokenHandle = 0;
    int token_id;
    int imp_level = TOKEN_IMP_LEVEL_IMPERSONATION;
    NTSTATUS status;
    OBJECT_ATTRIBUTES_MIN *oa = (OBJECT_ATTRIBUTES_MIN *)ObjectAttributes;
    SECURITY_QUALITY_OF_SERVICE_MIN *sqos = NULL;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtDuplicateToken");
    DBG_ARG_HEX("ExistingTokenHandle", ExistingTokenHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_UINT("EffectiveOnly", EffectiveOnly);
    DBG_SEP(); DBG_ARG_UINT("TokenType", TokenType);
    DBG_SEP(); DBG_ARG_HEX("NewTokenHandle", NewTokenHandle);
    DBG_END_ARGS();
    (void)DesiredAccess;

    if (!NewTokenHandle) return STATUS_INVALID_PARAMETER;
    status = ntdll_myos_token_handle_to_id(ExistingTokenHandle, &token_id);
    if (!NT_SUCCESS(status)) return status;

    if (oa && oa->SecurityQualityOfService)
    {
        sqos = (SECURITY_QUALITY_OF_SERVICE_MIN *)oa->SecurityQualityOfService;
        imp_level = (int)sqos->ImpersonationLevel;
    }

    return duplicate_token_with_lowbox(token_id, EffectiveOnly ? 1 : 0, (int)TokenType,
                                       imp_level, NewTokenHandle);
}

NTSTATUS __stdcall NtCreateLowBoxToken(
    HANDLE *TokenHandle,
    HANDLE ExistingTokenHandle,
    ACCESS_MASK DesiredAccess,
    OBJECT_ATTRIBUTES_MIN *ObjectAttributes,
    SID *AppContainerSid,
    ULONG CapabilityCount,
    SID_AND_ATTRIBUTES *Capabilities,
    ULONG HandleCount,
    HANDLE *Handles)
{
    if (TokenHandle) *TokenHandle = 0;
    int token_id;
    int token_type = TokenPrimary;
    int imp_level = TOKEN_IMP_LEVEL_IMPERSONATION;
    int dup_id;
    ULONG sid_len;
    NTSTATUS status;
    SECURITY_QUALITY_OF_SERVICE_MIN *sqos = NULL;

    DBG_ENTER("NTDLL", "NtCreateLowBoxToken");
    DBG_ARG_HEX("TokenHandle", TokenHandle);
    DBG_SEP(); DBG_ARG_HEX("ExistingTokenHandle", ExistingTokenHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_HEX("AppContainerSid", AppContainerSid);
    DBG_SEP(); DBG_ARG_UINT("CapabilityCount", CapabilityCount);
    DBG_SEP(); DBG_ARG_HEX("Capabilities", Capabilities);
    DBG_SEP(); DBG_ARG_UINT("HandleCount", HandleCount);
    DBG_SEP(); DBG_ARG_HEX("Handles", Handles);
    DBG_END_ARGS();
    (void)DesiredAccess;

    if (!TokenHandle || !AppContainerSid) return STATUS_INVALID_PARAMETER;
    if ((CapabilityCount && !Capabilities) || (HandleCount && !Handles))
        return STATUS_INVALID_PARAMETER;

    sid_len = nt_sid_length_from_ptr(AppContainerSid);
    if (!sid_len || sid_len > MAX_APPCONTAINER_SID_BYTES)
        return STATUS_INVALID_PARAMETER;

    status = ntdll_myos_token_handle_to_id(ExistingTokenHandle, &token_id);
    if (!NT_SUCCESS(status)) return status;
    if (myos_token_get_meta(token_id, &token_type, &imp_level) < 0)
        return STATUS_INVALID_HANDLE;

    if (ObjectAttributes && ObjectAttributes->SecurityQualityOfService)
    {
        sqos = (SECURITY_QUALITY_OF_SERVICE_MIN *)ObjectAttributes->SecurityQualityOfService;
        imp_level = (int)sqos->ImpersonationLevel;
    }

    dup_id = myos_token_duplicate(token_id, 0, token_type, imp_level);
    if (dup_id < 0) return STATUS_UNSUCCESSFUL;
    if (myos_token_set_appcontainer(dup_id, AppContainerSid, (int)sid_len, 1) < 0)
    {
        myos_token_close(dup_id);
        return STATUS_UNSUCCESSFUL;
    }
    status = token_metadata_copy_duplicate(token_id, dup_id);
    if (!NT_SUCCESS(status))
    {
        myos_token_close(dup_id);
        return status;
    }

    status = wrap_token_handle(dup_id, TokenHandle);
    myos_token_close(dup_id);
    return status;
}

NTSTATUS __stdcall NtCreateToken(
    HANDLE *TokenHandle,
    ACCESS_MASK DesiredAccess,
    OBJECT_ATTRIBUTES_MIN *ObjectAttributes,
    ULONG TokenType,
    LUID *AuthenticationId,
    LARGE_INTEGER_MIN *ExpirationTime,
    TOKEN_USER *User,
    TOKEN_GROUPS *Groups,
    TOKEN_PRIVILEGES *Privileges,
    TOKEN_OWNER *Owner,
    TOKEN_PRIMARY_GROUP *PrimaryGroup,
    TOKEN_DEFAULT_DACL *DefaultDacl,
    TOKEN_SOURCE_MIN *Source)
{
    if (TokenHandle) *TokenHandle = 0;
    SECURITY_QUALITY_OF_SERVICE_MIN *sqos = NULL;
    uint32_t user_sid = 0;
    uint32_t *group_sids = NULL;
    uint32_t present_privs = 0;
    uint32_t enabled_privs = 0;
    int token_id;
    int final_token_id;
    int imp_level = TOKEN_IMP_LEVEL_IMPERSONATION;
    NTSTATUS status;
    ULONG i;

    DBG_ENTER("NTDLL", "NtCreateToken");
    DBG_ARG_HEX("TokenHandle", TokenHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_UINT("TokenType", TokenType);
    DBG_SEP(); DBG_ARG_HEX("AuthenticationId", AuthenticationId);
    DBG_SEP(); DBG_ARG_HEX("ExpirationTime", ExpirationTime);
    DBG_SEP(); DBG_ARG_HEX("User", User);
    DBG_SEP(); DBG_ARG_HEX("Groups", Groups);
    DBG_SEP(); DBG_ARG_HEX("Privileges", Privileges);
    DBG_SEP(); DBG_ARG_HEX("Owner", Owner);
    DBG_SEP(); DBG_ARG_HEX("PrimaryGroup", PrimaryGroup);
    DBG_SEP(); DBG_ARG_HEX("DefaultDacl", DefaultDacl);
    DBG_SEP(); DBG_ARG_HEX("Source", Source);
    DBG_END_ARGS();
    (void)DesiredAccess;

    if (!TokenHandle || !AuthenticationId || !ExpirationTime || !User || !User->User.Sid ||
        !Groups || !Privileges || !Source)
        return STATUS_INVALID_PARAMETER;
    if (TokenType != TokenPrimary && TokenType != TokenImpersonation)
        return STATUS_INVALID_PARAMETER;
    if (Groups->GroupCount)
    {
        group_sids = (uint32_t *)ntdll_myos_zalloc(Groups->GroupCount * sizeof(*group_sids));
        if (!group_sids) return STATUS_NO_MEMORY;
    }

    if (myos_sid_from_nt_sid(User->User.Sid, &user_sid) < 0)
    {
        if (group_sids) myos_free(group_sids);
        return STATUS_INVALID_PARAMETER;
    }
    for (i = 0; i < Groups->GroupCount; i++)
    {
        if (!Groups->Groups[i].Sid)
        {
            if (group_sids) myos_free(group_sids);
            return STATUS_INVALID_PARAMETER;
        }
        if (myos_sid_from_nt_sid(Groups->Groups[i].Sid, &group_sids[i]) < 0)
        {
            if (group_sids) myos_free(group_sids);
            return STATUS_INVALID_PARAMETER;
        }
    }

    present_privs = privilege_present_mask_from_token_privileges(Privileges);
    enabled_privs = privilege_enabled_mask_from_token_privileges(Privileges);

    token_id = myos_token_create(user_sid, group_sids, (int)Groups->GroupCount, present_privs);
    if (token_id < 0)
    {
        if (group_sids) myos_free(group_sids);
        return STATUS_UNSUCCESSFUL;
    }
    if (group_sids) myos_free(group_sids);

    if (present_privs != enabled_privs &&
        myos_token_adjust_privileges(token_id, 0, enabled_privs,
                                     present_privs & ~enabled_privs, 0, NULL, NULL) < 0)
    {
        myos_token_close(token_id);
        return STATUS_UNSUCCESSFUL;
    }

    final_token_id = token_id;
    if (ObjectAttributes && ObjectAttributes->SecurityQualityOfService)
    {
        sqos = (SECURITY_QUALITY_OF_SERVICE_MIN *)ObjectAttributes->SecurityQualityOfService;
        imp_level = (int)sqos->ImpersonationLevel;
    }
    if (TokenType != TokenPrimary || imp_level != TOKEN_IMP_LEVEL_IMPERSONATION)
    {
        final_token_id = myos_token_duplicate(token_id, 0, (int)TokenType, imp_level);
        myos_token_close(token_id);
        if (final_token_id < 0) return STATUS_UNSUCCESSFUL;
    }

    status = token_metadata_store_created_token(final_token_id, AuthenticationId,
                                                ExpirationTime, User, Groups, Owner,
                                                PrimaryGroup, DefaultDacl, Source);
    if (!NT_SUCCESS(status))
    {
        myos_token_close(final_token_id);
        return status;
    }

    status = wrap_token_handle(final_token_id, TokenHandle);
    myos_token_close(final_token_id);
    return status;
}

static void security_trace(const char *op, HANDLE h, ULONG parts, NTSTATUS st)     /* MYOS_FILE_TRACE */
{
    extern int ntdll_dir_trace_on(void);
    extern int __attribute__((cdecl)) snprintf(char *, size_t, const char *, ...);
    extern void ntdll_dir_trace(const char *op, HANDLE h, const char *path, const char *detail);
    char d[60];
    if (!ntdll_dir_trace_on()) return;
    snprintf(d, sizeof(d), "parts 0x%lx -> 0x%lx", (unsigned long)parts, (unsigned long)st);
    ntdll_dir_trace(op, h, NULL, d);
}

NTSTATUS __stdcall NtQuerySecurityObject(
    HANDLE Handle,
    ULONG SecurityInformation,
    PVOID SecurityDescriptor,
    ULONG Length,
    ULONG *ReturnLength)
{
    DBG_ENTER("NTDLL", "NtQuerySecurityObject");
    DBG_ARG_HEX("Handle", Handle);
    DBG_SEP(); DBG_ARG_UINT("SecurityInformation", SecurityInformation);
    DBG_SEP(); DBG_ARG_HEX("SecurityDescriptor", SecurityDescriptor);
    DBG_SEP(); DBG_ARG_UINT("Length", Length);
    DBG_SEP(); DBG_ARG_HEX("ReturnLength", ReturnLength);
    DBG_END_ARGS();

    {
        extern void ntdll_npipe_call_trace(const char *call, HANDLE handle, unsigned long arg, NTSTATUS st);
        NTSTATUS st = ntdll_myos_query_handle_security(Handle, SecurityInformation,
                                                       SecurityDescriptor, Length, ReturnLength);
        ntdll_npipe_call_trace("NtQuerySecurityObject", Handle, SecurityInformation, st);
        security_trace("security?", Handle, SecurityInformation, st);
        return st;
    }
}

NTSTATUS __stdcall NtSetSecurityObject(
    HANDLE Handle,
    ULONG SecurityInformation,
    PVOID SecurityDescriptor)
{
    DBG_ENTER("NTDLL", "NtSetSecurityObject");
    DBG_ARG_HEX("Handle", Handle);
    DBG_SEP(); DBG_ARG_UINT("SecurityInformation", SecurityInformation);
    DBG_SEP(); DBG_ARG_HEX("SecurityDescriptor", SecurityDescriptor);
    DBG_END_ARGS();

    {
        NTSTATUS st = ntdll_myos_set_handle_security(Handle, SecurityInformation, SecurityDescriptor);
        security_trace("security=", Handle, SecurityInformation, st);
        return st;
    }
}
