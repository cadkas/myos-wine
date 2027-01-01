/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_afd.c — \Device\Afd (Winsock) backend for Wine on MyOS
 *
 * Wine's ws2_32.dll talks to the "Ancillary Function Driver" through
 * NtOpenFile("\Device\Afd") + NtDeviceIoControlFile(IOCTL_AFD_*). On Linux
 * those IOCTLs are served by ntdll/unix/socket.c and wineserver's sock
 * object. Here they are mapped onto the MyOS socket syscalls (myos_net_*).
 *
 * Model:
 *   - An AFD handle is MYOS_NT_AFD_HANDLE_BASE + (slot << 2). The MyOS socket fd is
 *     created lazily by IOCTL_AFD_WINE_CREATE (family/type known only then).
 *   - All requests complete synchronously (the kernel has no async socket
 *     I/O). Blocking semantics are implemented with myos_net_poll(); a
 *     non-blocking socket returns STATUS_DEVICE_NOT_READY (WSAEWOULDBLOCK).
 *   - WSAEventSelect / WSAAsyncSelect are driven by a poller thread that
 *     watches registered sockets every 20 ms and signals the event / posts
 *     the window message with Windows' edge semantics (FD_READ re-armed by
 *     recv, FD_ACCEPT by accept, FD_WRITE/FD_CONNECT once, FD_CLOSE once).
 *   - ws2_32's unix-side name resolution (getaddrinfo, gethostbyname, ...)
 *     is served by myos_afd_unix_call() via the __wine_unix_call dispatcher.
 */

#include "ntdll_myos_helpers.h"
#include "ntdll_myos_handles.h"   /* NT handle ranges (A4) */
extern int __attribute__((cdecl)) _snprintf(char *str, size_t len, const char *format, ...);
#include "dll_debug.h"
#include <stddef.h>

/* MyOS syscall declarations come from myos.h (via ntdll_myos_helpers.h). */

extern NTSTATUS __stdcall NtSetEvent(HANDLE, PVOID);
extern NTSTATUS __stdcall NtResetEvent(HANDLE, PVOID);
extern NTSTATUS __attribute__((stdcall)) NtQueueApcThreadEx(HANDLE, HANDLE, void *, PVOID, PVOID, PVOID);
extern NTSTATUS __attribute__((stdcall)) LdrGetDllHandle(const WCHAR *, ULONG, const UNICODE_STRING *, void **);
extern void * __attribute__((stdcall)) RtlFindExportedRoutineByName(void *ImageBase, const char *Name);

/* ---- NT status codes used by ws2_32's NtStatusToWSAError -------------- */
#ifndef STATUS_DEVICE_NOT_READY
#define STATUS_DEVICE_NOT_READY          ((NTSTATUS)0xC00000A3L)
#endif
#ifndef STATUS_IO_TIMEOUT
#define STATUS_IO_TIMEOUT                ((NTSTATUS)0xC00000B5L)
#endif
#ifndef STATUS_PIPE_DISCONNECTED
#define STATUS_PIPE_DISCONNECTED         ((NTSTATUS)0xC00000B0L)
#endif
#ifndef STATUS_INVALID_CONNECTION
#define STATUS_INVALID_CONNECTION        ((NTSTATUS)0xC0000140L)
#endif
#ifndef STATUS_ADDRESS_ALREADY_EXISTS
#define STATUS_ADDRESS_ALREADY_EXISTS    ((NTSTATUS)0xC000020AL)
#endif
#ifndef STATUS_CONNECTION_RESET
#define STATUS_CONNECTION_RESET          ((NTSTATUS)0xC000020DL)
#endif
#ifndef STATUS_CONNECTION_REFUSED
#define STATUS_CONNECTION_REFUSED        ((NTSTATUS)0xC0000236L)
#endif
#ifndef STATUS_CONNECTION_ACTIVE
#define STATUS_CONNECTION_ACTIVE         ((NTSTATUS)0xC000023BL)
#endif
#ifndef STATUS_NETWORK_UNREACHABLE
#define STATUS_NETWORK_UNREACHABLE       ((NTSTATUS)0xC000023CL)
#endif
#ifndef STATUS_HOST_UNREACHABLE
#define STATUS_HOST_UNREACHABLE          ((NTSTATUS)0xC000023DL)
#endif
#ifndef STATUS_ADDRESS_ALREADY_ASSOCIATED
#define STATUS_ADDRESS_ALREADY_ASSOCIATED ((NTSTATUS)0xC0000238L)
#endif
#ifndef STATUS_INVALID_ADDRESS_COMPONENT
#define STATUS_INVALID_ADDRESS_COMPONENT ((NTSTATUS)0xC0000207L)
#endif
#ifndef STATUS_BUFFER_TOO_SMALL
#define STATUS_BUFFER_TOO_SMALL          ((NTSTATUS)0xC0000023L)
#endif
#ifndef STATUS_INVALID_PARAMETER
#define STATUS_INVALID_PARAMETER         ((NTSTATUS)0xC000000DL)
#endif
#ifndef STATUS_NOT_IMPLEMENTED
#define STATUS_NOT_IMPLEMENTED           ((NTSTATUS)0xC0000002L)
#endif
#ifndef STATUS_ACCESS_DENIED
#define STATUS_ACCESS_DENIED             ((NTSTATUS)0xC0000022L)
#endif
#ifndef STATUS_NO_MEMORY
#define STATUS_NO_MEMORY                 ((NTSTATUS)0xC0000017L)
#endif
#ifndef STATUS_SUCCESS
#define STATUS_SUCCESS                   ((NTSTATUS)0x00000000L)
#endif
#ifndef STATUS_INVALID_DEVICE_REQUEST
#define STATUS_INVALID_DEVICE_REQUEST    ((NTSTATUS)0xC0000010L)
#endif

typedef struct { union { NTSTATUS Status; void *Pointer; }; ULONG_PTR Information; } AFD_IO_STATUS_BLOCK;

/* ---- Wine AFD protocol (include/wine/afd.h) ---------------------------- */
#define AFD_CTL_CODE(dev, fn, method) (((dev) << 16) | ((fn) << 2) | (method))
#define IOCTL_AFD_BIND            AFD_CTL_CODE(1, 0x800, 3)
#define IOCTL_AFD_LISTEN          AFD_CTL_CODE(1, 0x802, 3)
#define IOCTL_AFD_RECV            AFD_CTL_CODE(1, 0x805, 3)
#define IOCTL_AFD_RECV_DATAGRAM   AFD_CTL_CODE(1, 0x806, 3)
#define IOCTL_AFD_POLL            AFD_CTL_CODE(1, 0x809, 0)
#define IOCTL_AFD_GETSOCKNAME     AFD_CTL_CODE(1, 0x80b, 3)
#define IOCTL_AFD_EVENT_SELECT    AFD_CTL_CODE(1, 0x821, 3)
#define IOCTL_AFD_GET_EVENTS      AFD_CTL_CODE(1, 0x822, 3)
#define WINE_AFD_IOC(x)           AFD_CTL_CODE(0x12, (x), 0)
#define WINE_AFD_IOC_INDEX(code)  (((code) >> 2) & 0xfff)
#define WINE_AFD_IS_WINE_IOC(code) ((((code) >> 16) & 0xffff) == 0x12)

enum {
    AFD_WINE_CREATE = 200, AFD_WINE_ACCEPT, AFD_WINE_ACCEPT_INTO, AFD_WINE_CONNECT,
    AFD_WINE_SHUTDOWN, AFD_WINE_RECVMSG, AFD_WINE_SENDMSG, AFD_WINE_TRANSMIT,
    AFD_WINE_ADDRESS_LIST_CHANGE, AFD_WINE_FIONBIO, AFD_WINE_COMPLETE_ASYNC,
    AFD_WINE_FIONREAD, AFD_WINE_SIOCATMARK, AFD_WINE_GET_INTERFACE_LIST,
    AFD_WINE_KEEPALIVE_VALS, AFD_WINE_MESSAGE_SELECT, AFD_WINE_GETPEERNAME,
    AFD_WINE_DEFER, AFD_WINE_GET_INFO, AFD_WINE_GET_SO_ACCEPTCONN,
    AFD_WINE_GET_SO_BROADCAST, AFD_WINE_SET_SO_BROADCAST, AFD_WINE_GET_SO_ERROR,
    AFD_WINE_GET_SO_KEEPALIVE, AFD_WINE_SET_SO_KEEPALIVE, AFD_WINE_GET_SO_LINGER,
    AFD_WINE_SET_SO_LINGER, AFD_WINE_GET_SO_OOBINLINE, AFD_WINE_SET_SO_OOBINLINE,
    AFD_WINE_SET_SO_RCVBUF, AFD_WINE_GET_SO_RCVBUF, AFD_WINE_SET_SO_RCVTIMEO,
    AFD_WINE_GET_SO_RCVTIMEO, AFD_WINE_GET_SO_REUSEADDR, AFD_WINE_SET_SO_REUSEADDR,
    AFD_WINE_SET_SO_SNDBUF, AFD_WINE_GET_SO_SNDBUF, AFD_WINE_GET_SO_SNDTIMEO,
    AFD_WINE_SET_SO_SNDTIMEO,
    /* 239..282: IP/IPV6/IPX options */
    AFD_WINE_SET_IP_ADD_MEMBERSHIP = 239,
    AFD_WINE_GET_IP_OPTIONS = 254,
    AFD_WINE_GET_IP_TTL = 260, AFD_WINE_SET_IP_TTL = 261,
    AFD_WINE_GET_IPV6_V6ONLY = 279, AFD_WINE_SET_IPV6_V6ONLY = 280,
    AFD_WINE_GET_IPX_PTYPE = 281, AFD_WINE_SET_IPX_PTYPE = 282,
    AFD_WINE_GET_IRLMP_ENUMDEVICES = 283,
    AFD_WINE_GET_TCP_NODELAY = 284, AFD_WINE_SET_TCP_NODELAY = 285,
    AFD_WINE_GET_IPV6_RECVHOPLIMIT = 286, AFD_WINE_SET_IPV6_RECVTCLASS = 291,
    AFD_WINE_GET_SO_CONNECT_TIME = 292,
    AFD_WINE_GET_IP_RECVTTL = 293, AFD_WINE_SET_IP_RECVTOS = 296,
    AFD_WINE_GET_SO_EXCLUSIVEADDRUSE = 297, AFD_WINE_SET_SO_EXCLUSIVEADDRUSE = 298,
    AFD_WINE_GET_TCP_KEEPALIVE = 299, AFD_WINE_SET_TCP_KEEPALIVE = 300,
    AFD_WINE_GET_TCP_KEEPCNT = 301, AFD_WINE_SET_TCP_KEEPCNT = 302,
    AFD_WINE_GET_TCP_KEEPINTVL = 303, AFD_WINE_SET_TCP_KEEPINTVL = 304,
};

#define AFD_POLL_READ           0x0001
#define AFD_POLL_OOB            0x0002
#define AFD_POLL_WRITE          0x0004
#define AFD_POLL_HUP            0x0008
#define AFD_POLL_RESET          0x0010
#define AFD_POLL_CLOSE          0x0020
#define AFD_POLL_CONNECT        0x0040
#define AFD_POLL_ACCEPT         0x0080
#define AFD_POLL_CONNECT_ERR    0x0100

enum { AFD_POLL_BIT_READ = 0, AFD_POLL_BIT_OOB, AFD_POLL_BIT_WRITE, AFD_POLL_BIT_HUP,
       AFD_POLL_BIT_RESET, AFD_POLL_BIT_CLOSE, AFD_POLL_BIT_CONNECT, AFD_POLL_BIT_ACCEPT,
       AFD_POLL_BIT_CONNECT_ERR, AFD_POLL_BIT_COUNT = 13 };

#define AFD_MSG_OOB       0x0040
#define AFD_MSG_PEEK      0x0080
#define AFD_MSG_WAITALL   0x4000
#define AFD_MSG_NOWAIT    0x40000000   /* internal: overlapped (force_async) receive, never block */
#define AFD_RECV_FORCE_ASYNC 0x2

struct afd_create_params { int family, type, protocol; unsigned int flags; };
struct afd_listen_params { int unknown1; int backlog; int unknown2; };
struct afd_connect_params { int addr_len; int synchronous; /* addr follows */ };
struct afd_recvmsg_params {
    ULONGLONG control_ptr, addr_ptr, addr_len_ptr, ws_flags_ptr;
    int force_async; unsigned int count; ULONGLONG buffers_ptr;
};
struct afd_sendmsg_params {
    ULONGLONG addr_ptr; unsigned int addr_len, ws_flags; int force_async;
    unsigned int count; ULONGLONG buffers_ptr;
};
struct afd_recv_params { const void *buffers; unsigned int count; int recv_flags; int msg_flags; };
struct afd_recv_datagram_params { struct afd_recv_params r; void *addr; int *addr_len; };
#pragma pack(push, 4)
struct afd_poll_socket_64 { ULONGLONG socket; int flags; int status; };
struct afd_poll_params_64 {
    LONGLONG timeout; unsigned int count; UCHAR exclusive; UCHAR padding[3];
    struct afd_poll_socket_64 sockets[1];
};
#pragma pack(pop)
struct afd_event_select_params_64 { ULONGLONG event; int mask; };
struct afd_get_events_params { int flags; int status[13]; };
struct afd_message_select_params { ULONG handle; ULONG window; unsigned int message; int mask; };
struct afd_get_info_params { int family, type, protocol; };
struct afd_accept_into_params { ULONG accept_handle; unsigned int recv_len, local_len; };
struct afd_transmit_params { long long offset; uint64_t head_ptr, tail_ptr; uint32_t head_len, tail_len; ULONG file; uint32_t file_len, buffer_size, flags; };

typedef struct { ULONG len; char *buf; } WSABUF_AFD;

/* ---- WoW64: 32-bit callers ------------------------------------------------
 * wow64.dll hands the IOCTL buffers of a 32-bit program through unchanged, so
 * the structures that hold pointers or handles arrive in their 32-bit layout
 * (Wine's unix socket.c: in_wow64_call(); the server: the process machine). */
struct afd_wsabuf_32 { ULONG len; ULONG buf; };
struct afd_recv_params_32 { ULONG buffers; unsigned int count; int recv_flags; int msg_flags; };
struct afd_recv_datagram_params_32 { struct afd_recv_params_32 r; ULONG addr, addr_len; };
#pragma pack(push, 4)
struct afd_poll_socket_32 { ULONG socket; int flags; int status; };
struct afd_poll_params_32 {
    LONGLONG timeout; unsigned int count; UCHAR exclusive; UCHAR padding[3];
    struct afd_poll_socket_32 sockets[1];
};
#pragma pack(pop)
struct afd_event_select_params_32 { ULONG event; int mask; };

static int afd_wow64(void)
{
#if defined(MYOS_HAS_WOW64)
    return myos_wow64_is_process();
#else
    return 0;
#endif
}

/* the WSABUF array of a request as 64-bit entries; `stack` holds up to nstack of them.
 * NULL = no memory / bad count.  Release with afd_bufs_done(). */
static WSABUF_AFD *afd_bufs_in(const void *ptr, unsigned int count, WSABUF_AFD *stack, unsigned int nstack)
{
    const struct afd_wsabuf_32 *b32 = (const struct afd_wsabuf_32 *)ptr;
    WSABUF_AFD *b;
    if (!afd_wow64() || !ptr) return (WSABUF_AFD *)ptr;
    if (count > 4096) return NULL;
    b = count <= nstack ? stack : (WSABUF_AFD *)myos_alloc(count * sizeof(*b));
    if (!b) return NULL;
    for (unsigned int i = 0; i < count; i++) {
        b[i].len = b32[i].len;
        b[i].buf = (char *)(uintptr_t)b32[i].buf;
    }
    return b;
}
static void afd_bufs_done(WSABUF_AFD *b, const void *ptr, WSABUF_AFD *stack)
{
    if (b && (const void *)b != ptr && b != stack) myos_free(b);
}

/* ---- Winsock constants ------------------------------------------------- */
#define WS_AF_UNSPEC      0
#define WS_AF_INET        2
#define WS_AF_INET6       23
#define WS_SOCK_STREAM    1
#define WS_SOCK_DGRAM     2
#define WS_SOCK_RAW       3
#define WS_IPPROTO_TCP    6
#define WS_IPPROTO_UDP    17
#define WS_AI_PASSIVE     0x01
#define WS_AI_CANONNAME   0x02
#define WS_AI_NUMERICHOST 0x04
#define WS_NI_NUMERICHOST 0x02
#define WS_NI_NUMERICSERV 0x08
#define WSAEFAULT         10014
#define WSAEINVAL         10022
#define WSAENOBUFS        10055
#define WSAEAFNOSUPPORT   10047
#define WSAHOST_NOT_FOUND 11001
#define WSANO_RECOVERY    11003
#define WSANO_DATA        11004
#define ERROR_INSUFFICIENT_BUFFER 122
#define FD_READ_BIT 0
#define FD_WRITE_BIT 1
#define FD_OOB_BIT 2
#define FD_ACCEPT_BIT 3
#define FD_CONNECT_BIT 4
#define FD_CLOSE_BIT 5

#pragma pack(push, 1)
struct ws_sockaddr_in  { uint16_t family; uint16_t port; uint32_t addr; uint8_t zero[8]; };
struct ws_sockaddr_in6 { uint16_t family; uint16_t port; uint32_t flowinfo; uint8_t addr[16]; uint32_t scope_id; };
#pragma pack(pop)

struct ws_addrinfo {
    int ai_flags, ai_family, ai_socktype, ai_protocol;
    SIZE_T ai_addrlen;
    char *ai_canonname;
    void *ai_addr;
    struct ws_addrinfo *ai_next;
};
struct ws_hostent {
    char *h_name; char **h_aliases; short h_addrtype; short h_length; char **h_addr_list;
};

/* ---- Socket table ------------------------------------------------------ */
#define MYOS_NT_AFD_HANDLE_BASE MYOS_NTH_AFD_BASE   /* + (slot << 2): ntdll_myos_handles.h */
#define AFD_MAX_SOCKETS 512

/* Options the network part itself has no use for: a program reads back what it has set, and before that Windows' own
 * value (measured: probe sockopts). */
static const struct { short get, tcp, udp; } afd_kept_opts[] = {          /* the number behind `get` sets it */
    { 242, 1, 0 },      /* IP_DONTFRAGMENT */       { 246, 0, 0 },      /* IP_HDRINCL */
    { 248, 0, 0 },      /* IP_MULTICAST_IF */       { 250, 1, 1 },      /* IP_MULTICAST_LOOP */
    { 252, 1, 1 },      /* IP_MULTICAST_TTL */      { 256, 0, 0 },      /* IP_PKTINFO */
    { 258, 0, 0 },      /* IP_TOS */                { 260, 128, 128 },  /* IP_TTL */
    { 263, 0, 0 },      /* IP_UNICAST_IF */         { 266, 1, 0 },      /* IPV6_DONTFRAG */
    { 269, 1, 1 },      /* IPV6_MULTICAST_HOPS */   { 271, 0, 0 },      /* IPV6_MULTICAST_IF */
    { 273, 1, 1 },      /* IPV6_MULTICAST_LOOP */   { 275, 128, 128 },  /* IPV6_UNICAST_HOPS */
    { 277, 0, 0 },      /* IPV6_UNICAST_IF */       { 286, 0, 0 },      /* IPV6_RECVHOPLIMIT */
    { 288, 0, 0 },      /* IPV6_RECVPKTINFO */      { 290, 0, 0 },      /* IPV6_RECVTCLASS */
    { 293, 0, 0 },      /* IP_RECVTTL */            { 295, 0, 0 },      /* IP_RECVTOS */
    { 299, 7200, 0 },   /* TCP_KEEPALIVE */         { 301, 10, 0 },     /* TCP_KEEPCNT */
    { 303, 1, 0 },      /* TCP_KEEPINTVL */
};
#define AFD_KEPT_OPTS (sizeof(afd_kept_opts) / sizeof(afd_kept_opts[0]))

typedef struct {
    int      used;
    int      fd;                /* MyOS socket, -1 until WINE_CREATE */
    int      family, type, protocol;
    int      nonblock;
    int      bound, listening, connected, shutdown_recv, shutdown_send;
    int      rcvtimeo_ms, sndtimeo_ms;   /* 0 = infinite */
    int      broadcast, keepalive, oobinline, reuseaddr, exclusive, nodelay;
    int      linger_on, linger_sec;
    int      rcvbuf, sndbuf;
    int      v6only;
    int      kept[AFD_KEPT_OPTS];
    uint32_t kept_set;               /* one bit per entry: the program has set it */
    uint64_t connect_time_us;
    /* MSG_PEEK: data already taken from the kernel but not yet consumed */
    char    *peek_buf;
    uint32_t peek_len, peek_cap;
    myos_sockaddr_t peek_src;      /* datagram source (UDP) */
    /* WSAEventSelect / WSAAsyncSelect */
    HANDLE   sel_event;
    int      sel_mask;
    ULONG    msg_window;
    unsigned int msg_message;
    int      msg_mask;
    int      pending_flags;           /* AFD_POLL_* accumulated for GET_EVENTS */
    int      read_armed, accept_armed, write_armed, connect_armed, close_reported;
    int      is_loop;                 /* peer is 127/8 (Firefox PollableEvent) */
    /* A connect that does not wait (2026-12-23): the kernel sends the SYN and the program goes on.  Until then
     * connect() on a non-blocking socket held its thread until the peer answered - Chrome's network service makes
     * all its connections on one thread, one after the other, and stood still for 21 s at an address that did not
     * answer. */
    volatile int connecting;
    NTSTATUS connect_err;             /* the last connect failed with this: AFD_POLL_CONNECT_ERR until the next one */
    myos_sockaddr_t bound_addr;       /* what bind() was given: getsockname reports it (afd_fix_local) */
    HANDLE   completion_port;         /* CreateIoCompletionPort(): FileCompletionInformation */
    ULONG_PTR completion_key;
    ULONG    io_completion_flags;     /* SetFileCompletionNotificationModes(): FILE_SKIP_* */
    int      handle_inherit;          /* HANDLE_FLAG_INHERIT (Get/SetHandleInformation) */
    int      addr_wait;               /* SIO_ADDRESS_LIST_CHANGE was asked for */
} afd_socket_t;
extern NTSTATUS ntdll_nsi_address_change(HANDLE h, HANDLE event, void *io);
extern int ntdll_nsi_cancel(HANDLE h, void *iosb_user);

#ifndef MYOS_AFD_LOOPTRACE
#define MYOS_AFD_LOOPTRACE 0   /* diagnostic: trace loopback socket traffic (Firefox PollableEvent) */
#endif
#if MYOS_AFD_LOOPTRACE
static void afd_loop_log(const char *what, int fd, int n, int st)
{
    static int logged;
    char buf[128];
    if (logged++ > 3000) return;
    _snprintf(buf, sizeof(buf) - 1, "[AFD-LOOP] %s fd=%d n=%d st=0x%x tid=%d t=%llu\n", what, fd, n, (unsigned)st,
              myos_thread_self(), (unsigned long long)(myos_timer_get_monotonic_us() / 1000));
    buf[sizeof(buf) - 1] = 0;
    myos_print(buf);
}
#else
#define afd_loop_log(w, f, n, s) ((void)0)
#endif

static afd_socket_t afd_sockets[AFD_MAX_SOCKETS];
/* a helper request a cancel completes itself: what its completion needs, copied under afd_lock */
typedef struct {
    HANDLE event; void *apc; PVOID apc_ctx; void *iosb;
    HANDLE port; ULONG_PTR key;
    int origin_tid;
    ULONG_PTR progress;
    int data;                   /* a receive or send (no accept) */
} afd_async_done_t;
static int afd_async_cancel_locked(int slot, void *iosb, afd_async_done_t *now, int max, int *nnow, int *busy);
static void afd_async_wait_cancelled(int slot, void *iosb);   /* AcceptEx section */
static NTSTATUS afd_complete(HANDLE Event, void *ApcRoutine, PVOID ApcContext,
                             void *IoStatusBlock, NTSTATUS status, ULONG_PTR info, int origin_tid);
static volatile int afd_lock_word;
static int afd_poller_started;

static void afd_lock(void)   { while (__sync_lock_test_and_set(&afd_lock_word, 1)) myos_sleep(0); }
static void afd_unlock(void) { __sync_lock_release(&afd_lock_word); }

extern NTSTATUS __stdcall NtSetIoCompletion(HANDLE, ULONG_PTR, ULONG_PTR, NTSTATUS, ULONG);
#ifndef AFD_FILE_SKIP_COMPLETION_PORT_ON_SUCCESS
#define AFD_FILE_SKIP_COMPLETION_PORT_ON_SUCCESS 0x1
#endif

NTSTATUS ntdll_afd_set_completion(HANDLE h, HANDLE port, ULONG_PTR key);
NTSTATUS ntdll_afd_set_completion_flags(HANDLE h, ULONG flags);

/* ---- Asynchronous IOCTL_AFD_POLL (wepoll / Rust mio) ------------------
 * Windows semantics: the poll returns STATUS_PENDING and completes through the
 * handle's completion port (packet = ApcContext/OVERLAPPED) when a socket is
 * ready, the timeout elapses or the request is cancelled (NtCancelIoFile[Ex]).
 * The old implementation blocked the calling thread inside the IOCTL and never
 * posted a packet; mio (Firefox AudioIPC) then freed the OVERLAPPED while we
 * still wrote into it -> use-after-free crashes. */
#define AFD_MAX_PENDING_POLLS 128
typedef struct {
    int      used, cancelled;
    HANDLE   handle;                  /* AFD device handle the poll was issued on */
    struct afd_poll_params_64 *params;
    struct afd_poll_params_32 *out32; /* WoW64: the caller's buffer; params is then our own 64-bit copy */
    ULONG    in_len;
    void    *iosb;                    /* myos_iosb_async_ptr(): bit 0 = a 32-bit block */
    HANDLE   event;
    void    *apc, *apc_ctx;
    HANDLE   port; ULONG_PTR key;
    uint64_t deadline_us;             /* 0 = no timeout */
    int      origin_tid;              /* the thread that issued it: its APC goes there */
} afd_pending_poll_t;
static afd_pending_poll_t afd_pending[AFD_MAX_PENDING_POLLS];
static volatile int afd_pending_count;
static void afd_ensure_poller(void);

/* The poller's wake socket: a UDP socket on 127.0.0.1 that is always in its myos_net_poll set.
 * afd_poller_kick() sends it one byte when the set of watched sockets changes while the poller
 * waits (a poll went pending, (WSA)EventSelect / AsyncSelect changed, an event was re-armed) - at
 * most one datagram on the way.  Without it a re-armed or newly polled socket would wait for the
 * poller's timeout: every completion / re-submit cycle of an IOCP poll. */
static int afd_wake_fd = -1;
static uint16_t afd_wake_port;
static volatile int afd_poller_waiting, afd_kick_pending;

static void afd_poller_kick(void)
{
    if (afd_wake_fd < 0 || !afd_poller_waiting) return;
    if (__sync_lock_test_and_set(&afd_kick_pending, 1)) return;
    if (myos_net_sendto(afd_wake_fd, MYOS_IP_ADDR(127, 0, 0, 1), afd_wake_port, "k", 1) < 0)
        __sync_lock_release(&afd_kick_pending);
}

/* Closing a socket the poller is polling (2026-11-25).  The poller collects the kernel socket numbers
 * under afd_lock and polls them after dropping it; a number closed meanwhile could be given to another
 * process's new socket and the poll touched that one - since gate 22 the kernel refuses it
 * ("[SOCKET-DENY] ... poll on N", VS Code's network service on the Surface).  So a close whose number
 * is in the running poll, and held by no other handle of the table, kicks the poller and waits (lock
 * dropped, at most 250 ms) until that poll has returned - the next round does not collect it again -
 * and the socket is gone before closesocket() returns, as on Windows (a listener's port is free at
 * once).  The kernel close runs outside afd_lock: it may wait seconds for a FIN to drain (kernel
 * tcp_close), and every AFD call of the process used to wait with it. */
#define AFD_PIN_MAX 256
static int afd_polling_fds[AFD_PIN_MAX], afd_polling_n;
static volatile unsigned int afd_poll_round;   /* + 1 whenever the poller's myos_net_poll returned */
static volatile int afd_poller_tid, afd_poller_stuck;

static int afd_fd_in_poll(int fd)
{
    for (int i = 0; i < afd_polling_n; i++)
        if (afd_polling_fds[i] == fd) return 1;
    return 0;
}

/* afd_lock held on entry, released on return; the caller has taken the number out of its entry */
static void afd_release_fd(int fd)
{
    if (fd >= 0 && !afd_poller_stuck && afd_poller_tid != (int)myos_thread_self()) {
        int other = 0;
        uint64_t until = 0;
        for (int i = 0; i < AFD_MAX_SOCKETS; i++)
            if (afd_sockets[i].used && afd_sockets[i].fd == fd) { other = 1; break; }   /* stays ours */
        while (!other && afd_fd_in_poll(fd)) {
            unsigned int round = afd_poll_round;
            uint64_t now = myos_timer_get_monotonic_us();
            if (!until) until = now + 250000;
            else if (now >= until) { afd_poller_stuck = 1; break; }   /* no wait until it is back */
            afd_poller_kick();
            afd_unlock();
            while (afd_poll_round == round && myos_timer_get_monotonic_us() < until) myos_sleep(0);
            afd_lock();
        }
    }
    afd_unlock();
    if (fd >= 0) myos_net_close(fd);
}
static int afd_trace_on(void)
{
    static int st;
    if (!st) { const char *v = myos_getenv("MYOS_AFD_TRACE"); st = (v && v[0] == '1') ? 1 : -1; }
    return st == 1;
}
static void afd_trace_poll(const char *what, HANDLE h, const void *params, const void *iosb, const void *ctx, int a, int b)
{
    char buf[200];
    if (!afd_trace_on()) return;
    _snprintf(buf, sizeof(buf) - 1, "[AFDP] tid=%d %s h=%p params=%p iosb=%p ctx=%p %d %d\n",
              myos_thread_self(), what, h, params, iosb, ctx, a, b);
    buf[sizeof(buf) - 1] = 0;
    myos_print(buf);
}

static HANDLE afd_handle_from_slot(int slot)
{
    return (HANDLE)myos_nth_make(MYOS_NT_AFD_HANDLE_BASE, (uint32_t)slot);
}

static afd_socket_t *afd_from_handle(HANDLE h)
{
    int i = myos_nth_index(h, MYOS_NT_AFD_HANDLE_BASE, AFD_MAX_SOCKETS);
    if (i < 0 || !afd_sockets[i].used) return NULL;
    return &afd_sockets[i];
}

int ntdll_afd_is_handle(HANDLE h)
{
    return afd_from_handle(h) != NULL;
}

int ntdll_afd_get_fd(HANDLE h)
{
    afd_socket_t *s = afd_from_handle(h);
    return s ? s->fd : -1;
}

static void afd_reset_slot(afd_socket_t *s)
{
    memset(s, 0, sizeof(*s));
    s->fd = -1;
    s->rcvbuf = 65536;
    s->sndbuf = 65536;
    s->read_armed = 1;
    s->accept_armed = 1;
    s->write_armed = 1;
    s->connect_armed = 1;
}

/* Open an AFD handle (no MyOS socket yet). */
NTSTATUS ntdll_afd_open(HANDLE *handle_out)
{
    afd_lock();
    for (int i = 0; i < AFD_MAX_SOCKETS; i++) {
        if (afd_sockets[i].used) continue;
        afd_reset_slot(&afd_sockets[i]);
        afd_sockets[i].used = 1;
        afd_unlock();
        *handle_out = afd_handle_from_slot(i);
        return STATUS_SUCCESS;
    }
    afd_unlock();
    return STATUS_NO_MEMORY;
}

NTSTATUS ntdll_afd_set_completion(HANDLE h, HANDLE port, ULONG_PTR key)
{
    afd_socket_t *s = afd_from_handle(h);
    if (!s) return STATUS_INVALID_HANDLE;
    s->completion_port = port;
    s->completion_key = key;
    return STATUS_SUCCESS;
}

NTSTATUS ntdll_afd_set_completion_flags(HANDLE h, ULONG flags)
{
    afd_socket_t *s = afd_from_handle(h);
    if (!s) return STATUS_INVALID_HANDLE;
    s->io_completion_flags = flags;
    return STATUS_SUCCESS;
}

/* Get/SetHandleInformation on a socket (NtQueryObject / NtSetInformationObject with the handle-flag
 * class): libuv (Node.js, Bun = claude.exe) makes every socket non-inheritable right after
 * creating it, and kernelbase's SetHandleInformation asks for the current flags first - that query
 * failed for AFD handles, every Node/Bun socket ended with EBADF (listen, connect, UDP bind). */
int ntdll_afd_get_handle_inherit(HANDLE h, int *inherit)
{
    afd_socket_t *s = afd_from_handle(h);
    if (!s) return -1;
    *inherit = s->handle_inherit;
    return 0;
}

int ntdll_afd_set_handle_inherit(HANDLE h, int inherit)
{
    afd_socket_t *s = afd_from_handle(h);
    if (!s) return -1;
    s->handle_inherit = inherit ? 1 : 0;
    return 0;
}

/* a finished poll (count = ready sockets) written in the 32-bit layout; returns its size */
static ULONG_PTR afd_poll_out32(const struct afd_poll_params_64 *p64, struct afd_poll_params_32 *p32)
{
    unsigned int n = p64->count;
    p32->count = n;
    for (unsigned int i = 0; i < n; i++) {
        p32->sockets[i].socket = (ULONG)p64->sockets[i].socket;
        p32->sockets[i].flags = p64->sockets[i].flags;
        p32->sockets[i].status = p64->sockets[i].status;
    }
    return offsetof(struct afd_poll_params_32, sockets) + n * sizeof(p32->sockets[0]);
}

extern NTSTATUS ntdll_myos_queue_user_apc_tid(int tid, void *routine, PVOID arg1, PVOID arg2, PVOID arg3);
/* The completion routine of an overlapped request runs in the thread that issued it: Windows
 * queues the APC to the issuer.  A helper or poller thread that finishes the request must not use
 * the current-thread pseudo handle - the APC landed in the helper, which exited right after, and
 * the issuer waited forever.  Win32-OpenSSH reads sockets with WSARecv + completion routine
 * (socketio_WSARecv): sshd-auth hung in "expecting SSH2_MSG_NEWKEYS" with the client's packet
 * already taken out of the socket.  origin_tid 0 = the current thread. */
static void afd_queue_apc(int origin_tid, void *routine, PVOID ctx, PVOID iosb)
{
    if (origin_tid > 0 && origin_tid != (int)myos_thread_self())
        ntdll_myos_queue_user_apc_tid(origin_tid, routine, ctx, iosb, NULL);
    else
        NtQueueApcThreadEx((HANDLE)(intptr_t)-2, NULL, routine, ctx, iosb, NULL);
}

/* complete one pending poll (called without the AFD lock held) */
static void afd_pending_finish(afd_pending_poll_t p, NTSTATUS status, ULONG_PTR info)
{
    if (p.out32) {
        /* the result goes to the 32-bit caller in its layout; our copy is done */
        if (status == STATUS_SUCCESS) info = afd_poll_out32(p.params, p.out32);
        myos_free(p.params);
    }
    myos_iosb_async_set(p.iosb, status, info);
    if (p.event) NtSetEvent(p.event, NULL);
    if (p.apc) afd_queue_apc(p.origin_tid, p.apc, p.apc_ctx, myos_iosb_async_user(p.iosb));
    if (p.port && p.apc_ctx) NtSetIoCompletion(p.port, p.key, (ULONG_PTR)p.apc_ctx, status, (ULONG)info);
}

/* NtCancelIoFile(Ex) on an AFD handle: cancel the pending polls of that handle and the requests
 * its helper threads serve (iosb != NULL: only the one with this IO_STATUS_BLOCK).  Returns the
 * count.  Like Windows, a cancelled request is complete when this returns: what nobody is working
 * on is completed here (IOSB, event, APC to the issuer, port packet), a request its helper is
 * completing right now is waited for (bounded, no lock held).  Before, helper requests were only
 * marked and their thread completed them up to 100 ms later - into an OVERLAPPED the program may
 * have freed already (Win32-OpenSSH: CancelIo, SleepEx(0, TRUE), closesocket, free). */
static int afd_end_io(HANDLE h, void *iosb, NTSTATUS data_status);
int ntdll_afd_cancel_io(HANDLE h, void *iosb)
{
    afd_socket_t *s = afd_from_handle(h);
    return (s && s->addr_wait ? ntdll_nsi_cancel(h, iosb) : 0) + afd_end_io(h, iosb, STATUS_CANCELLED);
}
/* other addresses (ntdll_myos_nsi.c): the event of WSAEventSelect */
void ntdll_afd_addresses_changed(HANDLE h) { afd_socket_t *s = afd_from_handle(h); if (s && s->sel_event) NtSetEvent(s->sel_event, NULL); }
/* data_status: what a receive or send ends with */
static int afd_end_io(HANDLE h, void *iosb, NTSTATUS data_status)
{
    afd_pending_poll_t done[16];
    afd_async_done_t now[16];
    int n = 0, accepts = 0, nnow = 0, busy = 0, slot = -1;
    afd_socket_t *hs = afd_from_handle(h);
    afd_lock();
    if (hs) {
        slot = (int)(hs - afd_sockets);
        accepts = afd_async_cancel_locked(slot, iosb, now, 16, &nnow, &busy);
    }
    for (int i = 0; i < AFD_MAX_PENDING_POLLS && n < 16; i++) {
        afd_pending_poll_t *p = &afd_pending[i];
        if (!p->used || p->handle != h) continue;
        if (iosb && myos_iosb_async_user(p->iosb) != iosb) continue;
        done[n++] = *p;
        p->used = 0;
        afd_pending_count--;
    }
    afd_unlock();
    for (int i = 0; i < n; i++) {
        afd_trace_poll("cancel", done[i].handle, done[i].params, done[i].iosb, done[i].apc_ctx, 0, 0);
        afd_pending_finish(done[i], STATUS_CANCELLED, 0);
    }
    for (int i = 0; i < nnow; i++) {
        NTSTATUS st = now[i].data ? data_status : STATUS_CANCELLED;
        afd_complete(now[i].event, now[i].apc, now[i].apc_ctx, now[i].iosb, st, now[i].progress, now[i].origin_tid);
        if (now[i].port && now[i].apc_ctx)
            NtSetIoCompletion(now[i].port, now[i].key, (ULONG_PTR)now[i].apc_ctx, st, (ULONG)now[i].progress);
    }
    if (busy) afd_async_wait_cancelled(slot, iosb);
    if (afd_trace_on() && !n && !accepts) afd_trace_poll("cancel-none", h, NULL, iosb, NULL, 0, 0);
    return n + accepts;
}

/* Thread exit (NtTerminateThread of the calling thread, 2026-11-25): the AFD polls and helper requests
 * this thread issued on sockets not bound to a completion port are cancelled now, in this thread, while
 * its stack is still there (Windows' thread rundown; port-bound I/O is not tied to its thread).  The same
 * completion as ntdll_afd_cancel_io, without the completion routine (a terminated thread gets no user
 * APC).  Returns the count. */
static int afd_async_cancel_tid_locked(int tid, afd_async_done_t *now, int max, int *nnow, int *busy);
static void afd_async_wait_cancelled_tid(int tid);
int ntdll_afd_thread_rundown(int tid)
{
    afd_pending_poll_t done[16];
    afd_async_done_t now[16];
    int total = 0;
    if (tid <= 0) return 0;
    for (;;) {                                   /* in batches of 16 */
        int n = 0, nnow = 0, busy = 0, k;
        afd_lock();
        k = afd_async_cancel_tid_locked(tid, now, 16, &nnow, &busy);
        for (int i = 0; i < AFD_MAX_PENDING_POLLS && n < 16; i++) {
            afd_pending_poll_t *p = &afd_pending[i];
            if (!p->used || p->origin_tid != tid || p->port) continue;
            done[n++] = *p;
            p->used = 0;
            afd_pending_count--;
        }
        afd_unlock();
        for (int i = 0; i < n; i++) {
            done[i].apc = NULL;
            afd_trace_poll("rundown", done[i].handle, done[i].params, done[i].iosb, done[i].apc_ctx, 0, 0);
            afd_pending_finish(done[i], STATUS_CANCELLED, 0);
        }
        for (int i = 0; i < nnow; i++)
            afd_complete(now[i].event, NULL, now[i].apc_ctx, now[i].iosb, STATUS_CANCELLED,
                         now[i].progress, now[i].origin_tid);
        if (busy) afd_async_wait_cancelled_tid(tid);
        total += n + k;
        if (n < 16 && nnow < 16) break;
    }
    return total;
}

NTSTATUS ntdll_afd_close(HANDLE h)
{
    afd_socket_t *s = afd_from_handle(h);
    int fd;
    if (!s) return STATUS_INVALID_HANDLE;
    if (s->addr_wait) ntdll_nsi_cancel(h, NULL);
    /* what was on its way on a connection ends as "the connection was aborted" (build/apptest/apps/sockwait.c = Windows 11) */
    afd_end_io(h, NULL, s->type == 1 /* SOCK_STREAM */ ? (NTSTATUS)0xC0000241 /* STATUS_CONNECTION_ABORTED */ : STATUS_CANCELLED);
    afd_lock();
    fd = s->fd;
    if (s->peek_buf) myos_free(s->peek_buf);
    s->peek_buf = NULL;
    s->peek_len = s->peek_cap = 0;
    s->used = 0;
    s->fd = -1;
    afd_release_fd(fd);                         /* unlocks; waits for a poll that uses the number */
    return STATUS_SUCCESS;
}

/* ---- Duplicating and inheriting sockets ----------------------------------
 * The kernel counts the references to a socket per process (kernel/socket.c refs[slot]): one
 * more handle is one more reference - myos_net_transfer_to_pid() adds one for any process, our
 * own included - and every handle's close drops one, so the socket lives until the last handle
 * of the last process is closed.  The handles themselves are entries of this table, so a second
 * handle is a second entry with the socket's configuration and its own per-handle state
 * (event select, completion port, pending polls).
 * Win32-OpenSSH's sshd hands each accepted connection to sshd-session.exe that way:
 * WSADuplicateSocketW(own pid) + WSASocketW(FROM_PROTOCOL_INFO) = DuplicateHandle of the socket
 * (Wine's WS_DuplicateSocket ignores a failed DuplicateHandle and WSASocketW then returned
 * socket 0: posix_spawn gave up silently), then CreateProcess with the duplicate as the child's
 * stdin/stdout in an explicit handle list.  A child gets inherited sockets under the same handle
 * values through the hidden variable "=MyOSSockets=" (ntdll_afd_inherit_spec, read by
 * init_user_process_params in wine_src/dlls/ntdll/env.c -> ntdll_afd_inherit_install). */
static void afd_reset_handle_state(afd_socket_t *d)
{
    d->peek_buf = NULL;
    d->peek_len = d->peek_cap = 0;
    d->sel_event = NULL;
    d->sel_mask = 0;
    d->msg_window = 0;
    d->msg_message = 0;
    d->msg_mask = 0;
    d->pending_flags = 0;
    d->read_armed = d->accept_armed = d->write_armed = d->connect_armed = 1;
    d->close_reported = 0;
    d->completion_port = NULL;
    d->completion_key = 0;
    d->io_completion_flags = 0;
    d->handle_inherit = 0;
}

/* NtDuplicateObject of a socket handle inside this process.  Everything happens under the AFD
 * lock: ntdll_afd_close() of the same handle in another thread drops the kernel reference under
 * it too, so the socket cannot be closed - and its kernel number given to a new socket - between
 * looking the handle up and adding the copy's reference (a syscall under the lock, like the close). */
NTSTATUS ntdll_afd_duplicate(HANDLE h, HANDLE *out, int inherit)
{
    afd_socket_t *s;
    int i;

    if (!out) return STATUS_INVALID_PARAMETER;
    afd_lock();
    s = afd_from_handle(h);
    if (!s) { afd_unlock(); return STATUS_INVALID_HANDLE; }
    for (i = 0; i < AFD_MAX_SOCKETS; i++)
        if (!afd_sockets[i].used) break;
    if (i == AFD_MAX_SOCKETS) { afd_unlock(); return STATUS_NO_MEMORY; }
    if (s->fd >= 0 && myos_net_transfer_to_pid(s->fd, (uint32_t)myos_get_pid()) < 0) {
        afd_unlock();
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    afd_sockets[i] = *s;
    afd_reset_handle_state(&afd_sockets[i]);
    /* a socket that is connected already does not report FD_CONNECT again through the copy */
    if (s->connected) afd_sockets[i].connect_armed = 0;
    /* Not covered: data an emulated MSG_PEEK already took out of the kernel socket stays in the
     * original handle's buffer - the copy reads behind it, and it is lost when the original is
     * closed first (a peek buffer per kernel socket would be needed). */
    afd_sockets[i].handle_inherit = inherit ? 1 : 0;
    afd_sockets[i].used = 1;
    afd_unlock();
    *out = afd_handle_from_slot(i);
    return STATUS_SUCCESS;
}

/* the sockets a child inherits without an explicit list: every one marked inheritable */
int ntdll_afd_collect_inheritable(HANDLE *out, int max)
{
    int n = 0;
    afd_lock();
    for (int i = 0; i < AFD_MAX_SOCKETS && n < max; i++)
        if (afd_sockets[i].used && afd_sockets[i].handle_inherit && afd_sockets[i].fd >= 0)
            out[n++] = afd_handle_from_slot(i);
    afd_unlock();
    return n;
}

#define AFD_INH_NONBLOCK   0x0001
#define AFD_INH_BOUND      0x0002
#define AFD_INH_LISTENING  0x0004
#define AFD_INH_CONNECTED  0x0008
#define AFD_INH_SHUT_RECV  0x0010
#define AFD_INH_SHUT_SEND  0x0020
#define AFD_INH_LOOP       0x0040
#define AFD_INH_REUSEADDR  0x0080
#define AFD_INH_NODELAY    0x0100
#define AFD_INH_KEEPALIVE  0x0200
#define AFD_INH_BROADCAST  0x0400
#define AFD_INH_OOBINLINE  0x0800
#define AFD_INH_EXCLUSIVE  0x1000
#define AFD_INH_V6ONLY     0x2000
#define AFD_INH_LINGER     0x4000

/* The value of "=MyOSSockets=" for a child that inherits `list` (handles of this table):
 * "<our pid>;<handle>,<socket>,<family>,<type>,<protocol>,<flags>,<rcvtimeo>,<sndtimeo>,
 *  <linger sec>,<rcvbuf>,<sndbuf>,0,<bound address as hex>;...;S,<stdin>,<stdout>,<stderr>"
 * (all hex).  std[i] = a socket handle of the list the child gets as that std handle, else 0.
 * Returns the number of sockets written (0 = nothing to pass). */
int ntdll_afd_inherit_spec(const HANDLE *list, int n, const HANDLE std[3], char *out, size_t cap)
{
    static const char hexd[] = "0123456789abcdef";
    size_t used;
    int count = 0;

    if (!out || cap < 64) return 0;
    /* creator: process id and the creating thread (the kernel names the creating task as the
     * child's parent - a worker thread when one created it) */
    used = (size_t)_snprintf(out, cap, "%x.%x", (unsigned)myos_get_pid(), (unsigned)myos_thread_self());
    afd_lock();
    for (int k = 0; k < n; k++) {
        afd_socket_t *s = afd_from_handle(list[k]);
        unsigned flags;
        const unsigned char *a;
        int w;
        if (!s || s->fd < 0) continue;
        flags = (s->nonblock ? AFD_INH_NONBLOCK : 0) | (s->bound ? AFD_INH_BOUND : 0) |
                (s->listening ? AFD_INH_LISTENING : 0) | (s->connected ? AFD_INH_CONNECTED : 0) |
                (s->shutdown_recv ? AFD_INH_SHUT_RECV : 0) | (s->shutdown_send ? AFD_INH_SHUT_SEND : 0) |
                (s->is_loop ? AFD_INH_LOOP : 0) | (s->reuseaddr ? AFD_INH_REUSEADDR : 0) |
                (s->nodelay ? AFD_INH_NODELAY : 0) | (s->keepalive ? AFD_INH_KEEPALIVE : 0) |
                (s->broadcast ? AFD_INH_BROADCAST : 0) | (s->oobinline ? AFD_INH_OOBINLINE : 0) |
                (s->exclusive ? AFD_INH_EXCLUSIVE : 0) | (s->v6only ? AFD_INH_V6ONLY : 0) |
                (s->linger_on ? AFD_INH_LINGER : 0);
        if (used + 160 + 2 * sizeof(s->bound_addr) >= cap) break;
        w = _snprintf(out + used, cap - used, ";%x,%x,%x,%x,%x,%x,%x,%x,%x,%x,%x,%x,",
                      (unsigned)(uintptr_t)list[k], (unsigned)s->fd, (unsigned)s->family, (unsigned)s->type,
                      (unsigned)s->protocol, flags, (unsigned)s->rcvtimeo_ms, (unsigned)s->sndtimeo_ms,
                      (unsigned)s->linger_sec, (unsigned)s->rcvbuf, (unsigned)s->sndbuf, 0u);
        if (w <= 0) break;
        used += (size_t)w;
        a = (const unsigned char *)&s->bound_addr;
        for (size_t b = 0; b < sizeof(s->bound_addr); b++) {
            out[used++] = hexd[a[b] >> 4];
            out[used++] = hexd[a[b] & 15];
        }
        out[used] = 0;
        count++;
    }
    afd_unlock();
    if (count && std && used + 40 < cap)
        _snprintf(out + used, cap - used, ";S,%x,%x,%x", (unsigned)(uintptr_t)std[0],
                  (unsigned)(uintptr_t)std[1], (unsigned)(uintptr_t)std[2]);
    return count;
}

static int afd_parse_hex(const char **p, unsigned *v)
{
    unsigned r = 0;
    int digits = 0;
    while (**p) {
        char c = **p;
        int d = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 :
                (c >= 'A' && c <= 'F') ? c - 'A' + 10 : -1;
        if (d < 0) break;
        r = (r << 4) | (unsigned)d;
        (*p)++;
        digits++;
    }
    *v = r;
    return digits;
}

/* The child's side: install the sockets a parent passed (spec = the value of "=MyOSSockets=")
 * under their handle values.  The parent added this process's kernel references before it let
 * the process run.  std_out[i] = the socket handle to use as std handle i, else 0.  A spec
 * written for another child (an environment passed on by a program: the parent pid differs) is
 * ignored.  Returns the number of sockets installed. */
int ntdll_afd_inherit_install(const char *spec, ULONG_PTR std_out[3])
{
    const char *p = spec;
    unsigned ppid, ptid = 0, v, mine;
    int count = 0;

    if (std_out) std_out[0] = std_out[1] = std_out[2] = 0;
    if (!p || !afd_parse_hex(&p, &ppid)) return 0;
    if (*p == '.') { p++; afd_parse_hex(&p, &ptid); }
    /* written for this process: its creator is that process or thread (0 = the creator has ended
     * already; the kernel only lets us use sockets we hold references to anyway) */
    mine = (unsigned)myos_get_parent_pid();
    if (mine && mine != ppid && mine != ptid) return 0;
    while (*p == ';') {
        unsigned f[12];
        int i;
        p++;
        if (*p == 'S') {
            p++;
            for (i = 0; i < 3 && *p == ','; i++) {
                p++;
                if (!afd_parse_hex(&p, &v)) break;
                if (std_out) std_out[i] = v;
            }
            break;
        }
        for (i = 0; i < 12; i++) {
            if (!afd_parse_hex(&p, &f[i])) break;
            if (*p != ',') break;
            p++;
        }
        if (i < 12) break;
        {
            unsigned h = f[0];
            afd_socket_t *s;
            unsigned char addr[sizeof(((afd_socket_t *)0)->bound_addr)];
            size_t b;
            for (b = 0; b < sizeof(addr); b++) {
                const char *q = p;
                unsigned byte;
                char two[3] = { q[0], q[0] ? q[1] : 0, 0 };
                const char *tp = two;
                if (!q[0] || !q[1] || afd_parse_hex(&tp, &byte) != 2) break;
                addr[b] = (unsigned char)byte;
                p += 2;
            }
            if (b < sizeof(addr)) break;
            if (myos_nth_index((HANDLE)(uintptr_t)h, MYOS_NT_AFD_HANDLE_BASE, AFD_MAX_SOCKETS) < 0) continue;
            afd_lock();
            s = &afd_sockets[myos_nth_index((HANDLE)(uintptr_t)h, MYOS_NT_AFD_HANDLE_BASE, AFD_MAX_SOCKETS)];
            if (!s->used) {
                afd_reset_slot(s);
                s->used = 1;
                s->fd = (int)f[1];
                s->family = (int)f[2];
                s->type = (int)f[3];
                s->protocol = (int)f[4];
                s->nonblock = (f[5] & AFD_INH_NONBLOCK) != 0;
                s->bound = (f[5] & AFD_INH_BOUND) != 0;
                s->listening = (f[5] & AFD_INH_LISTENING) != 0;
                s->connected = (f[5] & AFD_INH_CONNECTED) != 0;
                s->shutdown_recv = (f[5] & AFD_INH_SHUT_RECV) != 0;
                s->shutdown_send = (f[5] & AFD_INH_SHUT_SEND) != 0;
                s->is_loop = (f[5] & AFD_INH_LOOP) != 0;
                s->reuseaddr = (f[5] & AFD_INH_REUSEADDR) != 0;
                s->nodelay = (f[5] & AFD_INH_NODELAY) != 0;
                s->keepalive = (f[5] & AFD_INH_KEEPALIVE) != 0;
                s->broadcast = (f[5] & AFD_INH_BROADCAST) != 0;
                s->oobinline = (f[5] & AFD_INH_OOBINLINE) != 0;
                s->exclusive = (f[5] & AFD_INH_EXCLUSIVE) != 0;
                s->v6only = (f[5] & AFD_INH_V6ONLY) != 0;
                s->linger_on = (f[5] & AFD_INH_LINGER) != 0;
                s->rcvtimeo_ms = (int)f[6];
                s->sndtimeo_ms = (int)f[7];
                s->linger_sec = (int)f[8];
                s->rcvbuf = (int)f[9];
                s->sndbuf = (int)f[10];
                if (s->connected) s->connect_armed = 0;   /* no FD_CONNECT for a connected socket */
                memcpy(&s->bound_addr, addr, sizeof(addr));
                s->handle_inherit = 1;           /* inherited handles keep the flag */
                count++;
            }
            afd_unlock();
        }
    }
    if (count) {
        char line[96];
        _snprintf(line, sizeof(line), "[AFD-INHERIT] pid %d: %d socket(s) from parent %u\n",
                  (int)myos_get_pid(), count, ppid);
        myos_print(line);
    }
    return count;
}

/* ---- Address conversion ------------------------------------------------ */
static uint16_t ws_ntohs(uint16_t v) { return (uint16_t)((v >> 8) | (v << 8)); }

static int ws_sockaddr_to_myos(const void *sa, int len, myos_sockaddr_t *out)
{
    const struct ws_sockaddr_in *in = (const struct ws_sockaddr_in *)sa;
    memset(out, 0, sizeof(*out));
    if (!sa || len < 4) return -1;
    if (in->family == WS_AF_INET) {
        if (len < (int)sizeof(struct ws_sockaddr_in)) return -1;
        out->family = MYOS_AF_INET;
        out->port = ws_ntohs(in->port);
        out->v4 = in->addr;
        return 0;
    }
    if (in->family == WS_AF_INET6) {
        const struct ws_sockaddr_in6 *in6 = (const struct ws_sockaddr_in6 *)sa;
        static const uint8_t v4mapped_prefix[12] = { 0,0,0,0,0,0,0,0,0,0,0xff,0xff };
        if (len < (int)sizeof(struct ws_sockaddr_in6)) return -1;
        out->port = ws_ntohs(in6->port);
        if (memcmp(in6->addr, v4mapped_prefix, 12) == 0) {
            /* ::ffff:a.b.c.d on a dual-stack socket (NSPR opens AF_INET6 with
             * V6ONLY=0 and connects to IPv4 targets this way): the kernel
             * connects by address family, so hand it a plain IPv4 address. */
            out->family = MYOS_AF_INET;
            memcpy(&out->v4, in6->addr + 12, 4);
            return 0;
        }
        out->family = MYOS_AF_INET6;
        memcpy(out->v6, in6->addr, 16);
        return 0;
    }
    return -1;
}

/* The local address as Windows reports it: the address the socket was bound to (127.0.0.1,
 * 0.0.0.0, ::, one of the machine's) until it is connected, then the kernel's answer.  Java's selector
 * pipe binds 127.0.0.1:0 (as ::ffff:127.0.0.1 on its dual-stack socket) and connects to what
 * getsockname reports. */
static void afd_fix_local(const afd_socket_t *s, myos_sockaddr_t *local)
{
    if (s->bound && !s->connected && s->bound_addr.family) {
        uint16_t port = local->port ? local->port : s->bound_addr.port;
        *local = s->bound_addr;
        local->port = port;
    }
}

/* a socket that sends or listens without having been bound has "any" address from then on */
static void afd_bound_to_any(afd_socket_t *s)
{
    if (s->bound) return;
    memset(&s->bound_addr, 0, sizeof(s->bound_addr));
    s->bound_addr.family = s->family == WS_AF_INET6 ? MYOS_AF_INET6 : MYOS_AF_INET;
    s->bound = 1;
}

/* Returns bytes written (or needed when out==NULL). */
static int ws_sockaddr_from_myos(const myos_sockaddr_t *in, int family_hint, void *out, int out_len)
{
    if (in->family == MYOS_AF_INET6 || family_hint == WS_AF_INET6) {
        struct ws_sockaddr_in6 a;
        memset(&a, 0, sizeof(a));
        a.family = WS_AF_INET6;
        a.port = ws_ntohs(in->port);
        if (in->family == MYOS_AF_INET6) memcpy(a.addr, in->v6, 16);
        else if (in->v4) { a.addr[10] = 0xff; a.addr[11] = 0xff; memcpy(a.addr + 12, &in->v4, 4); }
        if (out) {
            if (out_len < (int)sizeof(a)) return -1;
            memcpy(out, &a, sizeof(a));
        }
        return (int)sizeof(a);
    } else {
        struct ws_sockaddr_in a;
        memset(&a, 0, sizeof(a));
        a.family = WS_AF_INET;
        a.port = ws_ntohs(in->port);
        a.addr = in->v4;
        if (out) {
            if (out_len < (int)sizeof(a)) return -1;
            memcpy(out, &a, sizeof(a));
        }
        return (int)sizeof(a);
    }
}

/* ---- Polling helpers --------------------------------------------------- */
static int afd_poll_fd(int fd, int events, int timeout_ms)
{
    myos_pollfd_t p;
    p.fd = fd; p.events = (uint16_t)events; p.revents = 0;
    if (myos_net_poll(&p, 1, timeout_ms) <= 0) return 0;
    return p.revents;
}

/* A connect on its way: has the kernel finished it?  1 = still connecting. */
static int afd_connect_check(afd_socket_t *s)
{
    int st;

    if (!s->connecting) return 0;
    st = myos_net_getopt(s->fd, MYOS_SOCKOPT_CONNECT);
    if (st > 0) return 1;
    if (!st) {
        myos_sockaddr_t pa;
        if (myos_net_getpeername(s->fd, &pa) == 0 && pa.family == MYOS_AF_INET && (pa.v4 & 0xff) == 127) s->is_loop = 1;
        s->connect_time_us = myos_timer_get_monotonic_us();
        s->connected = 1;
    }
    else s->connect_err = st == -2 ? STATUS_IO_TIMEOUT : STATUS_CONNECTION_REFUSED;
    s->write_armed = 1;
    s->connect_armed = 1;
    __sync_synchronize();
    s->connecting = 0;                /* last: another thread that finds 0 sees the result */
    return 0;
}

/* Current AFD_POLL_* state of a socket (level-triggered). */
static int afd_current_flags(afd_socket_t *s, int *err_status)
{
    int flags = 0;
    int rev;

    if (err_status) *err_status = 0;
    if (s->fd < 0) return 0;
    if (afd_connect_check(s)) return 0;
    if (s->connect_err) { if (err_status) *err_status = (int)s->connect_err; return AFD_POLL_CONNECT_ERR; }
    rev = afd_poll_fd(s->fd, MYOS_POLL_IN | MYOS_POLL_OUT, 0);
    if (s->peek_len && !s->listening) rev |= MYOS_POLL_IN;   /* peeked data is readable */
    if (rev & MYOS_POLL_ERR) return AFD_POLL_RESET;
    if (rev & MYOS_POLL_IN) {
        if (s->listening) flags |= AFD_POLL_ACCEPT;
        else flags |= AFD_POLL_READ;
    }
    if (rev & MYOS_POLL_HUP) {
        flags |= AFD_POLL_HUP;
        if (s->type == WS_SOCK_STREAM && myos_net_getopt(s->fd, MYOS_SOCKOPT_CONNECT) == -3) flags |= AFD_POLL_RESET;   /* not the peer's FIN */
    }
    if (rev & MYOS_POLL_OUT) {
        flags |= AFD_POLL_WRITE;
        if (s->type == WS_SOCK_STREAM) flags |= AFD_POLL_CONNECT;
    }
    if (s->type != WS_SOCK_STREAM) flags |= AFD_POLL_WRITE;   /* UDP always writable */
    return flags;
}

/* Wait until one of `want` (AFD_POLL_*) is true. Returns the flags or 0 on timeout. */
static int afd_wait_flags(afd_socket_t *s, int want, int timeout_ms)
{
    uint64_t start = myos_timer_get_monotonic_us();
    for (;;) {
        int f = afd_current_flags(s, NULL);
        if (f & (want | AFD_POLL_HUP | AFD_POLL_RESET)) return f;
        if (timeout_ms == 0) return 0;
        if (timeout_ms > 0) {
            uint64_t el = (myos_timer_get_monotonic_us() - start) / 1000;
            if (el >= (uint64_t)timeout_ms) return 0;
        }
        myos_sleep(1);
    }
}

/* ---- Poller thread for WSAEventSelect / WSAAsyncSelect ------------------ */
typedef intptr_t (__stdcall *pfn_NtUserPostMessage)(void *, unsigned int, uintptr_t, intptr_t);
static pfn_NtUserPostMessage afd_post_message;

static void afd_resolve_post_message(void)
{
    static const WCHAR win32u_name[] = { 'w','i','n','3','2','u','.','d','l','l',0 };
    UNICODE_STRING us;
    void *mod = NULL;

    if (afd_post_message) return;
    us.Buffer = (WCHAR *)win32u_name;
    us.Length = (USHORT)(10 * sizeof(WCHAR));
    us.MaximumLength = us.Length + sizeof(WCHAR);
    if (LdrGetDllHandle(NULL, 0, &us, &mod) == STATUS_SUCCESS && mod)
        afd_post_message = (pfn_NtUserPostMessage)RtlFindExportedRoutineByName(mod, "NtUserPostMessage");
}

/* Edge-filter level state into the events Windows would report now. */
static int afd_edge_events(afd_socket_t *s, int level, int mask)
{
    int out = 0;

    if ((mask & AFD_POLL_READ) && (level & AFD_POLL_READ)) {
        if (s->read_armed) { out |= AFD_POLL_READ; s->read_armed = 0; }
    } else if (!(level & AFD_POLL_READ)) s->read_armed = 1;

    if ((mask & AFD_POLL_ACCEPT) && (level & AFD_POLL_ACCEPT)) {
        if (s->accept_armed) { out |= AFD_POLL_ACCEPT; s->accept_armed = 0; }
    } else if (!(level & AFD_POLL_ACCEPT)) s->accept_armed = 1;

    if ((mask & AFD_POLL_WRITE) && (level & AFD_POLL_WRITE) && s->write_armed) {
        out |= AFD_POLL_WRITE; s->write_armed = 0;
    }
    if ((mask & AFD_POLL_CONNECT) && s->connected && s->connect_armed) {
        out |= AFD_POLL_CONNECT; s->connect_armed = 0;
    }
    if ((mask & (AFD_POLL_CONNECT | AFD_POLL_CONNECT_ERR)) && s->connect_err && s->connect_armed) {
        out |= AFD_POLL_CONNECT_ERR; s->connect_armed = 0;
    }
    if ((mask & (AFD_POLL_HUP | AFD_POLL_RESET)) && (level & (AFD_POLL_HUP | AFD_POLL_RESET)) &&
        !s->close_reported) {
        out |= level & (AFD_POLL_HUP | AFD_POLL_RESET); s->close_reported = 1;
    }
    return out;
}

static int afd_win32_from_flag(int afd_bit_flags, int *fd_bit)
{
    if (afd_bit_flags & AFD_POLL_READ)    { *fd_bit = FD_READ_BIT;    return 1 << FD_READ_BIT; }
    if (afd_bit_flags & AFD_POLL_WRITE)   { *fd_bit = FD_WRITE_BIT;   return 1 << FD_WRITE_BIT; }
    if (afd_bit_flags & AFD_POLL_OOB)     { *fd_bit = FD_OOB_BIT;     return 1 << FD_OOB_BIT; }
    if (afd_bit_flags & AFD_POLL_ACCEPT)  { *fd_bit = FD_ACCEPT_BIT;  return 1 << FD_ACCEPT_BIT; }
    if (afd_bit_flags & (AFD_POLL_CONNECT | AFD_POLL_CONNECT_ERR)) { *fd_bit = FD_CONNECT_BIT; return 1 << FD_CONNECT_BIT; }
    if (afd_bit_flags & (AFD_POLL_HUP | AFD_POLL_RESET)) { *fd_bit = FD_CLOSE_BIT; return 1 << FD_CLOSE_BIT; }
    return 0;
}

static int afd_poll_scan(struct afd_poll_params_64 *params, unsigned int count,
                         struct afd_poll_socket_64 *tmp, unsigned int *ready_out);

/* one pass over the pending asynchronous polls: complete the ready / expired ones */
static int afd_pending_service(void)
{
    afd_pending_poll_t done[16];
    ULONG_PTR done_info[16];
    int n = 0;
    uint64_t now;
    if (!afd_pending_count) return 0;
    now = myos_timer_get_monotonic_us();
    afd_lock();
    for (int i = 0; i < AFD_MAX_PENDING_POLLS && n < 16; i++) {
        afd_pending_poll_t *p = &afd_pending[i];
        struct afd_poll_socket_64 tmp[64];
        unsigned int ready = 0, cnt;
        if (!p->used) continue;
        cnt = p->params->count > 64 ? 64 : p->params->count;
        afd_poll_scan(p->params, cnt, tmp, &ready);
        if (!ready && !(p->deadline_us && now >= p->deadline_us)) continue;
        p->params->count = ready;
        for (unsigned int k = 0; k < ready; k++) p->params->sockets[k] = tmp[k];
        done_info[n] = offsetof(struct afd_poll_params_64, sockets) + ready * sizeof(p->params->sockets[0]);
        done[n++] = *p;
        p->used = 0;
        afd_pending_count--;
    }
    afd_unlock();
    for (int i = 0; i < n; i++) {
        afd_trace_poll("complete", done[i].handle, done[i].out32 ? (void *)done[i].out32 : (void *)done[i].params, done[i].iosb, done[i].apc_ctx, (int)done[i].params->count, (int)done_info[i]);
        afd_pending_finish(done[i], STATUS_SUCCESS, done_info[i]);
    }
    return n;
}

#define AFD_POLLER_FDS 256              /* the kernel's limit per myos_net_poll */
static int afd_poller_add(myos_pollfd_t *fds, int n, int fd, uint16_t ev)
{
    if (fd < 0 || !ev) return n;
    for (int i = 0; i < n; i++)
        if (fds[i].fd == fd) { fds[i].events |= ev; return n; }
    if (n >= AFD_POLLER_FDS) return n;
    fds[n].fd = fd; fds[n].events = ev; fds[n].revents = 0;
    return n + 1;
}

/* the kernel poll events that can make an AFD condition in `want` true */
static uint16_t afd_want_events(int want)
{
    uint16_t ev = 0;
    if (want & (AFD_POLL_READ | AFD_POLL_ACCEPT | AFD_POLL_OOB | AFD_POLL_HUP | AFD_POLL_RESET)) ev |= MYOS_POLL_IN;
    if (want & (AFD_POLL_WRITE | AFD_POLL_CONNECT | AFD_POLL_CONNECT_ERR)) ev |= MYOS_POLL_OUT;
    return ev;
}

static void afd_wake_open(void)
{
    myos_sockaddr_t a;
    int fd = myos_net_socket(MYOS_SOCK_UDP);
    if (fd < 0) return;
    if (myos_net_bind(fd, 0) < 0 || myos_net_getsockname(fd, &a) < 0 || !a.port) { myos_net_close(fd); return; }
    afd_wake_port = a.port;
    afd_wake_fd = fd;
}

/* Wait until a watched socket may have something new, the set changed (a kick) or the timeout:
 * 100 ms with a wake socket (20 ms without), never past the earliest pending deadline.  Returns how
 * many watched sockets the kernel reported (the wake socket not counted; it is drained here). */
static int afd_poller_wait(void)
{
    myos_pollfd_t fds[AFD_POLLER_FDS];
    int n = 0, ms, r, ready = 0;
    uint64_t now, first = 0;

    if (afd_wake_fd < 0) afd_wake_open();
    ms = afd_wake_fd >= 0 ? 100 : 20;
    if (afd_wake_fd >= 0) n = afd_poller_add(fds, n, afd_wake_fd, MYOS_POLL_IN);
    afd_poller_waiting = 1;                 /* before the set is read: a later change kicks */
    afd_lock();
    now = myos_timer_get_monotonic_us();
    for (int i = 0; i < AFD_MAX_PENDING_POLLS; i++) {
        afd_pending_poll_t *p = &afd_pending[i];
        unsigned int cnt;
        if (!p->used) continue;
        if (p->deadline_us && (!first || p->deadline_us < first)) first = p->deadline_us;
        cnt = p->params->count > 64 ? 64 : p->params->count;
        for (unsigned int k = 0; k < cnt; k++) {
            afd_socket_t *ps = afd_from_handle((HANDLE)(uintptr_t)p->params->sockets[k].socket);
            if (!ps || ps->fd < 0) { ms = 0; continue; }     /* the scan completes it at once */
            if (ps->connect_err && !(p->params->sockets[k].flags & AFD_POLL_CONNECT_ERR)) continue;   /* nothing more comes */
            n = afd_poller_add(fds, n, ps->fd, afd_want_events(p->params->sockets[k].flags));
        }
    }
    for (int i = 0; i < AFD_MAX_SOCKETS; i++) {
        afd_socket_t *es = &afd_sockets[i];
        int mask, want = 0;
        if (!es->used || es->fd < 0 || (!es->sel_event && !es->msg_window)) continue;
        mask = es->sel_event ? es->sel_mask : es->msg_mask;
        if (es->read_armed) want |= mask & AFD_POLL_READ;
        if (es->accept_armed) want |= mask & AFD_POLL_ACCEPT;
        if (es->write_armed) want |= mask & AFD_POLL_WRITE;
        if (es->connect_err && !es->connect_armed) continue;     /* failed and reported */
        if (es->connect_armed && !es->connected) want |= mask & (AFD_POLL_CONNECT | AFD_POLL_CONNECT_ERR);
        if (!es->close_reported) want |= mask & (AFD_POLL_HUP | AFD_POLL_RESET);
        n = afd_poller_add(fds, n, es->fd, afd_want_events(want));
    }
    afd_polling_n = 0;                          /* the numbers this poll uses (afd_release_fd) */
    for (int i = 0; i < n && afd_polling_n < AFD_PIN_MAX; i++)
        if (fds[i].fd != afd_wake_fd) afd_polling_fds[afd_polling_n++] = fds[i].fd;
    afd_unlock();
    if (first) {
        uint64_t left = first > now ? (first - now + 999) / 1000 : 0;
        if (left < (uint64_t)ms) ms = (int)left;
    }
    if (n == 0) { myos_sleep(2); afd_poller_waiting = 0; return 0; }
    r = myos_net_poll(fds, n, ms);
    afd_poller_waiting = 0;
    afd_lock();                                 /* the poll is over: its numbers may be closed */
    afd_polling_n = 0;
    afd_poll_round++;
    afd_poller_stuck = 0;
    afd_unlock();
    if (r > 0) {
        for (int i = 0; i < n; i++) {
            if (!fds[i].revents) continue;
            if (fds[i].fd == afd_wake_fd) {
                char buf[64]; uint32_t ip; uint16_t port;
                while (myos_net_recvfrom(afd_wake_fd, buf, sizeof(buf), &ip, &port) > 0) { }
                __sync_lock_release(&afd_kick_pending);
            } else ready++;
        }
    }
    return ready;
}

/* a round woken by a socket that completed nothing, twice in a row: 10 ms pause (a condition the
 * kernel reports but the scan does not count as ready must not make the poller spin) */
static void afd_poller_guard(int ready, int done, int *idle)
{
    if (ready > 0 && !done) {
        if (++*idle >= 2) { myos_sleep(1); *idle = 0; }
    } else *idle = 0;
}

static void afd_poller_thread(void *arg)
{
    int idle = 0;
    (void)arg;
    afd_poller_tid = (int)myos_thread_self();
    for (;;) {
        int ready = afd_poller_wait();
        int done = afd_pending_service();
        for (int i = 0; i < AFD_MAX_SOCKETS; i++) {
            afd_socket_t *s = &afd_sockets[i];
            int level, new_events;

            if (!s->used || s->fd < 0) continue;
            if (!s->sel_event && !s->msg_window) continue;
            level = afd_current_flags(s, NULL);
            if (s->sel_event) {
                new_events = afd_edge_events(s, level, s->sel_mask);
                if (new_events) {
                    s->pending_flags |= new_events;
                    NtSetEvent(s->sel_event, NULL);
                    done++;
                }
            } else if (s->msg_window) {
                new_events = afd_edge_events(s, level, s->msg_mask);
                if (new_events) {
                    afd_resolve_post_message();
                    done++;
                    if (afd_post_message) {
                        int remaining = new_events;
                        while (remaining) {
                            int bit = 0;
                            int fd_event = afd_win32_from_flag(remaining, &bit);
                            if (!fd_event) break;
                            afd_post_message((void *)(uintptr_t)s->msg_window, s->msg_message,
                                             (uintptr_t)afd_handle_from_slot(i),
                                             (intptr_t)((unsigned)(fd_event & 0xffff) | (unsigned)(bit == FD_CONNECT_BIT && s->connect_err ?
                                                        (s->connect_err == STATUS_IO_TIMEOUT ? 10060 : 10061) :
                                                        bit == FD_CLOSE_BIT && (level & AFD_POLL_RESET) ? 10054 : 0) << 16));
                            /* clear the bits that mapped to this fd_event */
                            switch (bit) {
                            case FD_READ_BIT:    remaining &= ~AFD_POLL_READ; break;
                            case FD_WRITE_BIT:   remaining &= ~AFD_POLL_WRITE; break;
                            case FD_OOB_BIT:     remaining &= ~AFD_POLL_OOB; break;
                            case FD_ACCEPT_BIT:  remaining &= ~AFD_POLL_ACCEPT; break;
                            case FD_CONNECT_BIT: remaining &= ~(AFD_POLL_CONNECT | AFD_POLL_CONNECT_ERR); break;
                            default:             remaining &= ~(AFD_POLL_HUP | AFD_POLL_RESET); break;
                            }
                        }
                    }
                }
            }
        }
        afd_poller_guard(ready, done, &idle);
    }
}

static void afd_ensure_poller(void)
{
    if (afd_poller_started) return;
    afd_poller_started = 1;
    if (myos_thread_create(afd_poller_thread, NULL, 64 * 1024) < 0)
        afd_poller_started = 0;
}

/* ---- Completion ------------------------------------------------------- */
static NTSTATUS afd_complete(HANDLE Event, void *ApcRoutine, PVOID ApcContext,
                             void *IoStatusBlock, NTSTATUS status, ULONG_PTR info, int origin_tid)
{
    /* a request that went asynchronous for a 32-bit caller keeps a tagged pointer to its block */
    myos_iosb_async_set(IoStatusBlock, status, info);
    IoStatusBlock = myos_iosb_async_user(IoStatusBlock);
    /* NT semantics: the event is signalled when the request completes - synchronously too
     * (AcceptEx waits for it) - and it is CLEARED when a request is issued (ntdll_afd_ioctl
     * resets it on entry), so a stale signal can never satisfy the wait of the next request. */
    if (Event) NtSetEvent(Event, NULL);
    if (ApcRoutine) afd_queue_apc(origin_tid, ApcRoutine, ApcContext, IoStatusBlock);
    return status;
}

/* ---- I/O ------------------------------------------------------------- */
static NTSTATUS afd_do_recv_impl(afd_socket_t *s, WSABUF_AFD *bufs, unsigned int count,
                                 unsigned int ws_flags, void *addr_out, int *addr_len_io,
                                 ULONG_PTR *received);
static NTSTATUS afd_do_recv(afd_socket_t *s, WSABUF_AFD *bufs, unsigned int count,
                            unsigned int ws_flags, void *addr_out, int *addr_len_io,
                            ULONG_PTR *received)
{
    NTSTATUS st = afd_do_recv_impl(s, bufs, count, ws_flags, addr_out, addr_len_io, received);
    if (s && s->is_loop) afd_loop_log("recv", s->fd, (int)*received, (int)st);
    return st;
}

static NTSTATUS afd_do_recv_impl(afd_socket_t *s, WSABUF_AFD *bufs, unsigned int count,
                                 unsigned int ws_flags, void *addr_out, int *addr_len_io,
                                 ULONG_PTR *received)
{
    /* AFD_MSG_NOWAIT (internal): an overlapped request never blocks the caller - it goes
     * asynchronous on DEVICE_NOT_READY instead (blocking sockets too, like Windows) */
    int nowait = s->nonblock || (ws_flags & AFD_MSG_NOWAIT);
    int wait_ms = nowait ? 0 : (s->rcvtimeo_ms > 0 ? s->rcvtimeo_ms : -1);
    ULONG_PTR total = 0;
    int f;

    *received = 0;
    if (s->fd < 0) return STATUS_INVALID_HANDLE;
    if (afd_connect_check(s) || (s->type == WS_SOCK_STREAM && s->connect_err)) return STATUS_INVALID_CONNECTION;
    if (ws_flags & AFD_MSG_OOB) return STATUS_NOT_SUPPORTED;
    if (s->shutdown_recv) return STATUS_SUCCESS;

    /* Serve (or fill) the peek buffer first. A peek pulls one chunk from the
     * kernel into peek_buf and leaves it there; a normal recv drains it. */
    if (s->peek_len || (ws_flags & AFD_MSG_PEEK)) {
        if (!s->peek_len) {
            uint32_t want = 0;
            int r;
            for (unsigned int i = 0; i < count; i++) want += bufs[i].len;
            if (want > 65535) want = 65535;
            if (s->type == WS_SOCK_DGRAM) want = 65535;
            if (!want) return STATUS_SUCCESS;
            if (s->peek_cap < want) {
                char *nb = (char *)myos_alloc(want);
                if (!nb) return STATUS_NO_MEMORY;
                if (s->peek_buf) myos_free(s->peek_buf);
                s->peek_buf = nb;
                s->peek_cap = want;
            }
            f = afd_wait_flags(s, AFD_POLL_READ, wait_ms);
            if (!(f & (AFD_POLL_READ | AFD_POLL_HUP | AFD_POLL_RESET))) {
                if (nowait) return STATUS_DEVICE_NOT_READY;
                return STATUS_IO_TIMEOUT;
            }
            if (f & AFD_POLL_RESET) return STATUS_CONNECTION_RESET;
            memset(&s->peek_src, 0, sizeof(s->peek_src));
            r = (s->type == WS_SOCK_DGRAM)
                ? myos_net_recvfrom2(s->fd, s->peek_buf, (uint16_t)want, &s->peek_src)
                : myos_net_recv(s->fd, s->peek_buf, (uint16_t)want);
            if (r < 0) return STATUS_CONNECTION_RESET;
            s->peek_len = (uint32_t)r;
            if (r == 0) return STATUS_SUCCESS;   /* peer closed */
        }
        {
            uint32_t pos = 0;
            for (unsigned int i = 0; i < count && pos < s->peek_len; i++) {
                uint32_t n = s->peek_len - pos;
                if (n > bufs[i].len) n = bufs[i].len;
                memcpy(bufs[i].buf, s->peek_buf + pos, n);
                pos += n;
            }
            if (addr_out && addr_len_io && s->type == WS_SOCK_DGRAM) {
                int n = ws_sockaddr_from_myos(&s->peek_src, s->family, addr_out, *addr_len_io);
                if (n > 0) *addr_len_io = n;
            }
            *received = pos;
            if (!(ws_flags & AFD_MSG_PEEK)) {
                if (s->type == WS_SOCK_DGRAM || pos >= s->peek_len) s->peek_len = 0;
                else { memmove(s->peek_buf, s->peek_buf + pos, s->peek_len - pos); s->peek_len -= pos; }
            }
            return STATUS_SUCCESS;
        }
    }

    f = afd_wait_flags(s, AFD_POLL_READ, wait_ms);
    if (!(f & (AFD_POLL_READ | AFD_POLL_HUP | AFD_POLL_RESET))) {
        if (nowait) return STATUS_DEVICE_NOT_READY;
        return STATUS_IO_TIMEOUT;
    }
    if (f & AFD_POLL_RESET) return STATUS_CONNECTION_RESET;

    for (unsigned int i = 0; i < count; i++) {
        char *dst = bufs[i].buf;
        ULONG left = bufs[i].len;
        while (left) {
            uint16_t chunk = left > 65535 ? 65535 : (uint16_t)left;
            int r;
            if (s->type == WS_SOCK_DGRAM) {
                myos_sockaddr_t src;
                memset(&src, 0, sizeof(src));
                r = myos_net_recvfrom2(s->fd, dst, chunk, &src);
                if (r > 0 && addr_out && addr_len_io) {
                    int n = ws_sockaddr_from_myos(&src, s->family, addr_out, *addr_len_io);
                    if (n > 0) *addr_len_io = n;
                }
                if (r > 0) total += (ULONG_PTR)r;
                *received = total;
                return STATUS_SUCCESS;   /* one datagram per call */
            }
            r = myos_net_recv(s->fd, dst, chunk);
            if (r < 0) {
                if (total) { *received = total; return STATUS_SUCCESS; }
                return STATUS_CONNECTION_RESET;
            }
            if (r == 0) {
                /* no more data right now (or peer closed) */
                if (total || !(ws_flags & AFD_MSG_WAITALL)) { *received = total; return STATUS_SUCCESS; }
                f = afd_wait_flags(s, AFD_POLL_READ, wait_ms);
                if (!(f & AFD_POLL_READ)) { *received = total; return STATUS_SUCCESS; }
                continue;
            }
            total += (ULONG_PTR)r;
            dst += r;
            left -= (ULONG)r;
            if (!(ws_flags & AFD_MSG_WAITALL) && (ULONG)r < chunk) {
                *received = total;
                return STATUS_SUCCESS;
            }
        }
    }
    *received = total;
    return STATUS_SUCCESS;
}

static NTSTATUS afd_do_send_impl(afd_socket_t *s, const WSABUF_AFD *bufs, unsigned int count,
                                 const void *addr, unsigned int addr_len, ULONG_PTR *sent);
static NTSTATUS afd_do_send(afd_socket_t *s, const WSABUF_AFD *bufs, unsigned int count,
                            const void *addr, unsigned int addr_len, ULONG_PTR *sent)
{
    NTSTATUS st = afd_do_send_impl(s, bufs, count, addr, addr_len, sent);
    if (s && s->is_loop) afd_loop_log("send", s->fd, (int)*sent, (int)st);
    return st;
}

static NTSTATUS afd_do_send_impl(afd_socket_t *s, const WSABUF_AFD *bufs, unsigned int count,
                                 const void *addr, unsigned int addr_len, ULONG_PTR *sent)
{
    ULONG_PTR total = 0;

    *sent = 0;
    if (s->fd < 0) return STATUS_INVALID_HANDLE;
    if (afd_connect_check(s)) return STATUS_INVALID_CONNECTION;
    if (s->shutdown_send) return STATUS_PIPE_DISCONNECTED;

    if (s->type == WS_SOCK_DGRAM) {
        myos_sockaddr_t dst;
        /* coalesce buffers into one datagram */
        ULONG len = 0;
        char *tmp;
        for (unsigned int i = 0; i < count; i++) len += bufs[i].len;
        if (len > 65535) return STATUS_INVALID_PARAMETER;
        if (addr && addr_len) {
            if (ws_sockaddr_to_myos(addr, (int)addr_len, &dst) < 0) return STATUS_INVALID_ADDRESS_COMPONENT;
        } else {
            if (myos_net_getpeername(s->fd, &dst) < 0) return STATUS_INVALID_CONNECTION;
        }
        tmp = (char *)myos_alloc(len ? len : 1);
        if (!tmp) return STATUS_NO_MEMORY;
        len = 0;
        for (unsigned int i = 0; i < count; i++) { memcpy(tmp + len, bufs[i].buf, bufs[i].len); len += bufs[i].len; }
        {
            int r = myos_net_sendto2(s->fd, &dst, tmp, (uint16_t)len);
            myos_free(tmp);
            if (r < 0) return STATUS_NETWORK_UNREACHABLE;
            afd_bound_to_any(s);
        }
        *sent = len;
        return STATUS_SUCCESS;
    }

    if (!s->connected) return STATUS_INVALID_CONNECTION;
    for (unsigned int i = 0; i < count; i++) {
        const char *src = bufs[i].buf;
        ULONG left = bufs[i].len;
        int polled = 0;
        while (left) {
            uint16_t chunk = left > 8192 ? 8192 : (uint16_t)left;
            int r = myos_net_send(s->fd, src, chunk);
            if (r < 0) {
                if (total) { *sent = total; return STATUS_SUCCESS; }
                return STATUS_CONNECTION_RESET;
            }
            if (r == 0) {
                if (s->nonblock) { *sent = total; return total ? STATUS_SUCCESS : STATUS_DEVICE_NOT_READY; }
                /* The send buffer is full: wait until the kernel reports room - POLL_OUT is the
                 * room of the send buffer, woken by the ACK that frees it (2026-11-25).  An older
                 * kernel reports POLL_OUT for any established connection: a send that still finds
                 * no room after the poll said writable falls back to the 10-ms pause. */
                if (polled) { myos_sleep(1); polled = 0; continue; }
                polled = (afd_poll_fd(s->fd, MYOS_POLL_OUT, 1000) & MYOS_POLL_OUT) != 0;
                continue;
            }
            polled = 0;
            total += (ULONG_PTR)r;
            src += r;
            left -= (ULONG)r;
        }
    }
    *sent = total;
    return STATUS_SUCCESS;
}

static NTSTATUS afd_do_connect(afd_socket_t *s, const void *addr, int addr_len, int overlapped)
{
    myos_sockaddr_t dst;

    if (s->fd < 0) return STATUS_INVALID_HANDLE;
    if (ws_sockaddr_to_myos(addr, addr_len, &dst) < 0) return STATUS_INVALID_ADDRESS_COMPONENT;
    if (s->family == WS_AF_INET6 && s->v6only && dst.family == MYOS_AF_INET) return STATUS_INVALID_ADDRESS_COMPONENT;    /* ::ffff:a.b.c.d */
    if (s->type == WS_SOCK_STREAM) {
        if (afd_connect_check(s)) return STATUS_ADDRESS_ALREADY_ASSOCIATED;         /* WSAEALREADY */
        if (s->connected) return STATUS_CONNECTION_ACTIVE;
        s->connect_err = 0;
    }
    /* A non-blocking stream socket (and ConnectEx) never connects "at once" on Windows: connect() fails with
     * WSAEWOULDBLOCK, and FD_CONNECT / writability / the exception set report how it went. */
    if (s->type == WS_SOCK_STREAM && (s->nonblock || overlapped)) {
        if (myos_net_connect_start(s->fd, &dst) < 0) return STATUS_NETWORK_UNREACHABLE;
        s->bound = 1;
        s->connect_armed = 1;
        __sync_synchronize();
        s->connecting = 1;
        afd_poller_kick();
        return STATUS_DEVICE_NOT_READY;
    }
    if (myos_net_connect2(s->fd, &dst) < 0) {
        if (s->type == WS_SOCK_DGRAM) return STATUS_NETWORK_UNREACHABLE;      /* no route (IPv6 without an address) */
        int err = myos_net_getopt(s->fd, MYOS_SOCKOPT_ERROR);
        char buf[160];
        _snprintf(buf, sizeof(buf) - 1, "[AFD] connect fd=%d family=%d -> %u.%u.%u.%u:%u FAILED err=%d\n",
                  s->fd, dst.family, dst.v4 & 0xff, (dst.v4 >> 8) & 0xff, (dst.v4 >> 16) & 0xff, (dst.v4 >> 24) & 0xff,
                  dst.port, err);
        myos_print(buf);
        /* the kernel tells a reset (-1) from no answer within 21 s (-2): WSAETIMEDOUT for that */
        return err == -2 ? STATUS_IO_TIMEOUT : STATUS_CONNECTION_REFUSED;
    }
    s->connected = 1;
    if (s->type == WS_SOCK_DGRAM) return STATUS_SUCCESS;                       /* only the peer is remembered */
    if ((dst.v4 & 0xff) == 127) { s->is_loop = 1; afd_loop_log("connect", s->fd, dst.port, 0); }
    s->connect_time_us = myos_timer_get_monotonic_us();
    s->write_armed = 1;
    s->connect_armed = 1;
    afd_poller_kick();
    return STATUS_SUCCESS;
}

static NTSTATUS afd_do_accept(afd_socket_t *s, ULONG *handle_out)
{
    int wait_ms = s->nonblock ? 0 : -1;
    int f, nfd, slot = -1;

    if (s->fd < 0) return STATUS_INVALID_HANDLE;
    if (!s->listening) return STATUS_INVALID_PARAMETER;
    f = afd_wait_flags(s, AFD_POLL_ACCEPT, wait_ms);
    if (!(f & AFD_POLL_ACCEPT)) {
        if (s->nonblock) return STATUS_DEVICE_NOT_READY;
        return STATUS_CONNECTION_RESET;
    }
    nfd = myos_net_accept(s->fd);
    if (nfd < 0) return s->nonblock ? STATUS_DEVICE_NOT_READY : STATUS_CONNECTION_RESET;
    s->accept_armed = 1;

    afd_lock();
    for (int i = 0; i < AFD_MAX_SOCKETS; i++) {
        if (afd_sockets[i].used) continue;
        afd_reset_slot(&afd_sockets[i]);
        afd_sockets[i].used = 1;
        slot = i;
        break;
    }
    afd_unlock();
    if (slot < 0) { myos_net_close(nfd); return STATUS_NO_MEMORY; }
    afd_sockets[slot].fd = nfd;
    afd_sockets[slot].family = s->family;
    afd_sockets[slot].type = s->type;
    afd_sockets[slot].protocol = s->protocol;
    afd_sockets[slot].v6only = s->v6only;
    afd_sockets[slot].bound = 1;
    afd_sockets[slot].connected = 1;
    afd_sockets[slot].connect_time_us = myos_timer_get_monotonic_us();
    /* Windows semantics: the accepted socket inherits the listener's
     * non-blocking mode (NSPR relies on this: it never sets FIONBIO on
     * accepted sockets, and Firefox's PollableEvent then recv()s under a
     * mutex - a blocking recv here deadlocked the main thread). */
    afd_sockets[slot].nonblock = s->nonblock;
    if (s->nonblock) myos_net_setopt(nfd, MYOS_SOCKOPT_NONBLOCK, 1);
    {
        myos_sockaddr_t pa;
        if (myos_net_getpeername(nfd, &pa) == 0 && pa.family == MYOS_AF_INET && (pa.v4 & 0xff) == 127) {
            afd_sockets[slot].is_loop = 1;
            afd_loop_log("accept", nfd, s->fd, 0);
        }
    }
    *handle_out = (ULONG)(uintptr_t)afd_handle_from_slot(slot);
    return STATUS_SUCCESS;
}

/* ---- Poll (select / WSAPoll) ------------------------------------------ */
#ifndef MYOS_LONGPOLL_MS
#define MYOS_LONGPOLL_MS 0   /* diagnostic: log AFD polls that took >= N ms (0 = off) */
#endif
/* one readiness pass over the sockets of a poll request (no waiting) */
static int afd_poll_scan(struct afd_poll_params_64 *params, unsigned int count,
                         struct afd_poll_socket_64 *tmp, unsigned int *ready_out)
{
    unsigned int ready = 0;
    for (unsigned int i = 0; i < count; i++) {
        afd_socket_t *s = afd_from_handle((HANDLE)(uintptr_t)params->sockets[i].socket);
        int want = params->sockets[i].flags;
        int have;

        if (!s) {
            tmp[ready].socket = params->sockets[i].socket;
            tmp[ready].flags = AFD_POLL_CLOSE;
            tmp[ready].status = STATUS_INVALID_HANDLE;
            ready++;
            continue;
        }
        have = afd_current_flags(s, NULL);
        if (s->type == WS_SOCK_STREAM && !s->connected && !s->listening)
            have &= ~(AFD_POLL_WRITE | AFD_POLL_CONNECT);
        if (have & want) {
            tmp[ready].socket = params->sockets[i].socket;
            tmp[ready].flags = have & want;
            tmp[ready].status = (have & want & AFD_POLL_CONNECT_ERR) ? (int)s->connect_err : STATUS_SUCCESS;
            ready++;
        }
    }
    *ready_out = ready;
    return (int)ready;
}

/* relative/absolute AFD poll timeout -> milliseconds (-1 = infinite) */
static int afd_poll_timeout_ms(LONGLONG timeout)
{
    if (timeout == 0x7fffffffffffffffLL) return -1;
    if (timeout == 0) return 0;
    if (timeout < 0) return (int)((-timeout) / 10000);
    {
        LARGE_INTEGER now;
        extern NTSTATUS __stdcall NtQuerySystemTime(LARGE_INTEGER *);
        NtQuerySystemTime(&now);
        return timeout > now.QuadPart ? (int)((timeout - now.QuadPart) / 10000) : 0;
    }
}

static NTSTATUS afd_do_poll(struct afd_poll_params_64 *params, ULONG in_len, ULONG_PTR *info);

/* Asynchronous entry used by the IOCTL dispatcher.  Returns STATUS_PENDING after
 * registering the request, STATUS_SUCCESS when it completed immediately (caller
 * posts the completion like any synchronous IOCTL), or an error. */
static NTSTATUS afd_poll_async(HANDLE h, HANDLE Event, void *ApcRoutine, PVOID ApcContext, void *IoStatusBlock,
                               struct afd_poll_params_64 *params, ULONG in_len, ULONG_PTR *info,
                               struct afd_poll_params_32 *out32)
{
    afd_socket_t *dev = afd_from_handle(h);
    void *async_iosb = myos_iosb_async_ptr(IoStatusBlock);   /* before anything writes the block */
    struct afd_poll_socket_64 tmp[64];
    unsigned int count, n, ready = 0;
    int timeout_ms;

    if (!params || in_len < offsetof(struct afd_poll_params_64, sockets)) return STATUS_INVALID_PARAMETER;
    count = params->count;
    if (in_len < offsetof(struct afd_poll_params_64, sockets) + count * sizeof(params->sockets[0]))
        return STATUS_INVALID_PARAMETER;
    n = count > 64 ? 64 : count;
    timeout_ms = afd_poll_timeout_ms(params->timeout);
    afd_poll_scan(params, n, tmp, &ready);
    if (ready || timeout_ms == 0) {
        params->count = ready;
        for (unsigned int i = 0; i < ready; i++) params->sockets[i] = tmp[i];
        *info = offsetof(struct afd_poll_params_64, sockets) + ready * sizeof(params->sockets[0]);
        afd_trace_poll("immediate", h, params, IoStatusBlock, ApcContext, (int)ready, timeout_ms);
        return STATUS_SUCCESS;
    }
    /* nothing ready: asynchronous consumers (completion port, event or APC) get
     * STATUS_PENDING; a plain blocking caller keeps the old waiting loop */
    if (!(dev && dev->completion_port && ApcContext) && !Event && !ApcRoutine)
        return afd_do_poll(params, in_len, info);
    /* Everything the caller observes must be in place BEFORE the request is published: the
     * poller thread may complete it the moment it is in the table, and it then writes the IOSB
     * and signals the event.  Doing these two steps after the publish (as before) let the
     * completion's SUCCESS be overwritten with PENDING and its signal be erased by the reset,
     * after which ws2_32 returned with io.Status == PENDING, freed the poll buffer and issued
     * the next select() - and the poller later wrote the result into freed heap (Firefox parent:
     * "invalid block header" / "free block overwritten" on the Socket Thread, then crashes in
     * RtlFreeHeap / PR_JoinThread). */
    if ((uintptr_t)async_iosb & 1) myos_iosb_async_set(async_iosb, STATUS_PENDING, 0);
    else if (IoStatusBlock) ((AFD_IO_STATUS_BLOCK *)IoStatusBlock)->Status = STATUS_PENDING;
    /* NT clears the caller's event when a request goes asynchronous.  Wine's ws2_32 uses a
     * MANUAL-reset per-thread event and never resets it itself. */
    if (Event) NtResetEvent(Event, NULL);
    afd_lock();
    /* A poll re-issued with the IO_STATUS_BLOCK of one that is still pending means the caller
     * gave up on the old one (returned early) and has freed or reused its buffer: drop the old
     * entry without touching its memory (see above). */
    for (int i = 0; i < AFD_MAX_PENDING_POLLS; i++) {
        afd_pending_poll_t *p = &afd_pending[i];
        if (!p->used || p->handle != h || !IoStatusBlock || p->iosb != async_iosb) continue;
        p->used = 0;
        afd_pending_count--;
        if (p->out32) myos_free(p->params);            /* our copy; the caller's memory stays untouched */
        afd_unlock();
        afd_trace_poll("stale-dropped", h, p->out32, IoStatusBlock, p->apc_ctx, 0, 0);
        {
            static int logged;
            if (logged++ < 10) {
                char line[160];
                extern int __attribute__((cdecl)) _snprintf(char *, size_t, const char *, ...);
                _snprintf(line, sizeof(line), "[AFD] poll re-issued while the previous one with iosb %p was pending (tid %d): old entry dropped\n",
                          IoStatusBlock, (int)myos_thread_self());
                myos_print(line);
            }
        }
        afd_lock();
    }
    for (int i = 0; i < AFD_MAX_PENDING_POLLS; i++) {
        afd_pending_poll_t *p = &afd_pending[i];
        if (p->used) continue;
        memset(p, 0, sizeof(*p));
        p->handle = h;
        p->params = params;
        p->out32 = out32;
        p->in_len = in_len;
        p->iosb = async_iosb;
        p->event = Event;
        p->apc = ApcRoutine;
        p->apc_ctx = ApcContext;
        p->origin_tid = (int)myos_thread_self();
        p->port = dev ? dev->completion_port : NULL;
        p->key = dev ? dev->completion_key : 0;
        p->deadline_us = timeout_ms > 0 ? myos_timer_get_monotonic_us() + (uint64_t)timeout_ms * 1000ULL : 0;
        afd_pending_count++;
        p->used = 1;                                  /* publish last */
        afd_unlock();
        afd_trace_poll("pending", h, params, IoStatusBlock, ApcContext, (int)count, timeout_ms);
        afd_ensure_poller(); afd_poller_kick();
        return STATUS_PENDING;
    }
    afd_unlock();
    return afd_do_poll(params, in_len, info);           /* table full: fall back to blocking */
}

static NTSTATUS afd_do_poll(struct afd_poll_params_64 *params, ULONG in_len, ULONG_PTR *info)
{
    unsigned int count;
    int timeout_ms;
    uint64_t start;

    if (!params || in_len < offsetof(struct afd_poll_params_64, sockets)) return STATUS_INVALID_PARAMETER;
    count = params->count;
    if (in_len < offsetof(struct afd_poll_params_64, sockets) + count * sizeof(params->sockets[0]))
        return STATUS_INVALID_PARAMETER;

    if (params->timeout == 0x7fffffffffffffffLL || params->timeout == 0) timeout_ms = (params->timeout == 0) ? 0 : -1;
    else if (params->timeout < 0) timeout_ms = (int)((-params->timeout) / 10000);
    else {
        /* absolute time: approximate with relative-to-now via system time */
        LARGE_INTEGER now;
        extern NTSTATUS __stdcall NtQuerySystemTime(LARGE_INTEGER *);
        NtQuerySystemTime(&now);
        timeout_ms = params->timeout > now.QuadPart ? (int)((params->timeout - now.QuadPart) / 10000) : 0;
    }

    start = myos_timer_get_monotonic_us();
    {
    int loop_logged = 0;
    for (;;) {
        unsigned int ready = 0;
        struct afd_poll_socket_64 tmp[64];
        unsigned int n = count > 64 ? 64 : count;

        afd_poll_scan(params, n, tmp, &ready);
        if (!ready && timeout_ms != 0 && !loop_logged) {
            /* first iteration only: note which loop sockets are polled and with what */
            loop_logged = 1;
            for (unsigned int i = 0; i < n; i++) {
                afd_socket_t *s = afd_from_handle((HANDLE)(uintptr_t)params->sockets[i].socket);
                if (s && s->is_loop) afd_loop_log("poll-start", s->fd, params->sockets[i].flags, afd_current_flags(s, NULL));
            }
        }
        if (ready || timeout_ms == 0 ||
            (timeout_ms > 0 && (myos_timer_get_monotonic_us() - start) / 1000 >= (uint64_t)timeout_ms)) {
#if MYOS_LONGPOLL_MS
            {
                uint64_t el = (myos_timer_get_monotonic_us() - start) / 1000;
                static int logged;
                if (el >= MYOS_LONGPOLL_MS && logged < 400) {
                    char buf[160];
                    logged++;
                    _snprintf(buf, sizeof(buf) - 1, "[LONGPOLL] tid=%d n=%u ready=%u ms=%llu timeout=%d\n",
                              myos_thread_self(), count, ready, (unsigned long long)el, timeout_ms);
                    buf[sizeof(buf) - 1] = 0;
                    myos_print(buf);
                }
            }
#endif
            params->count = ready;
            for (unsigned int i = 0; i < ready; i++) params->sockets[i] = tmp[i];
            *info = offsetof(struct afd_poll_params_64, sockets) + ready * sizeof(params->sockets[0]);
            return STATUS_SUCCESS;
        }
        myos_sleep(1);
    }
    }
}

/* ---- Option helpers --------------------------------------------------- */
/* Integer socket options with a short buffer: Linux (and therefore Wine) returns
 * the low bytes for optlen 1..3 (IP_TOS, IP_TTL, IPV6_V6ONLY, ...).  Firefox's
 * QUIC code (neqo/quinn-udp) reads IPV6_V6ONLY with a 1-byte buffer; the old
 * STATUS_BUFFER_TOO_SMALL became WSAEFAULT "failed to initialize socket" and
 * every HTTP/3 attempt died (youtube.com stopped loading after the consent). */
static NTSTATUS afd_get_int(void *out, ULONG out_len, int value, ULONG_PTR *info)
{
    if (!out || out_len == 0) return STATUS_BUFFER_TOO_SMALL;
    if (out_len >= sizeof(int)) {
        *(int *)out = value;
        *info = sizeof(int);
    } else {
        unsigned char *b = (unsigned char *)out;
        for (ULONG i = 0; i < out_len; i++) b[i] = (unsigned char)(value >> (8 * i));
        *info = out_len;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS afd_set_int(const void *in, ULONG in_len, int *value)
{
    if (!in || in_len == 0) return STATUS_BUFFER_TOO_SMALL;
    if (in_len >= sizeof(int)) *value = *(const int *)in;
    else {
        const unsigned char *b = (const unsigned char *)in;
        int v = 0;
        for (ULONG i = 0; i < in_len; i++) v |= (int)b[i] << (8 * i);
        *value = v;
    }
    return STATUS_SUCCESS;
}

/* ---- Main IOCTL dispatcher -------------------------------------------- */

/* ---- AcceptEx (IOCTL_AFD_WINE_ACCEPT_INTO) ------------------------------
 * Accept a connection on the listener INTO an existing (unconnected) socket
 * handle, optionally receive the first recv_len bytes, and append the local
 * and remote addresses in GetAcceptExSockaddrs layout:
 *   [recv_len data][int len][sockaddr ... local_len total][int len][sockaddr ... rest]
 * Runs inline when a connection is already pending, otherwise on a helper
 * thread that completes the IOSB/event (AcceptEx is always overlapped). */
/* Requests completed by a helper thread - AcceptEx, and overlapped WSARecv / WSASend that cannot
 * finish at once (force_async) - are registered here (under afd_lock): closesocket / CancelIo(Ex)
 * must end them with STATUS_CANCELLED.  libuv (Node.js, Bun = claude.exe) keeps 32 AcceptEx
 * pending per listening socket and one overlapped zero-byte WSARecv per connection, and closes
 * a socket only when every one of them has come back through the completion port. */
typedef struct {
    int slot_a, slot_b;                 /* the sockets the request waits on (-1: none) */
    void *iosb;                         /* as myos_iosb_async_ptr() gave it */
    volatile int cancelled;
    /* who completes it: the helper thread claims it (CAS 0 -> 1) before it touches the caller's
     * buffers and holds the claim until its completion is written; a cancel that finds it
     * unclaimed takes it and completes it at once (afd_async_cancel_locked) */
    volatile int claimed;
    volatile int cancel_done;           /* a cancel took it and completed it */
    HANDLE event; void *apc; PVOID apc_ctx;   /* its completion, for a cancel that completes it */
    HANDLE port; ULONG_PTR key;
    int origin_tid;
    volatile ULONG_PTR progress;        /* send: bytes already sent (what a cancel reports) */
} afd_async_hdr_t;
#define AFD_MAX_ASYNC 1024
static afd_async_hdr_t *afd_async_reqs[AFD_MAX_ASYNC];

static int afd_async_register(afd_async_hdr_t *h)
{
    int ok = 0;
    afd_lock();
    for (int i = 0; i < AFD_MAX_ASYNC; i++)
        if (!afd_async_reqs[i]) { afd_async_reqs[i] = h; ok = 1; break; }
    afd_unlock();
    return ok;
}

static void afd_async_unregister(afd_async_hdr_t *h)
{
    afd_lock();
    for (int i = 0; i < AFD_MAX_ASYNC; i++)
        if (afd_async_reqs[i] == h) { afd_async_reqs[i] = NULL; break; }
    afd_unlock();
}

static int afd_async_match(const afd_async_hdr_t *h, int slot, void *iosb)
{
    if (!h || (h->slot_a != slot && h->slot_b != slot)) return 0;
    if (iosb && myos_iosb_async_user(h->iosb) != iosb) return 0;
    return 1;
}

/* under afd_lock: cancel the requests that use socket `slot` (iosb: only that one).  One that its
 * helper has not claimed is taken here: its completion goes to now[] (the caller completes it
 * after dropping the lock; the helper then only frees its context).  *busy = requests whose helper
 * is completing them right now.  Returns the number cancelled. */
static int afd_async_cancel_locked(int slot, void *iosb, afd_async_done_t *now, int max, int *nnow, int *busy)
{
    int n = 0;
    for (int i = 0; i < AFD_MAX_ASYNC; i++) {
        afd_async_hdr_t *h = afd_async_reqs[i];
        if (!afd_async_match(h, slot, iosb) || h->cancelled) continue;
        h->cancelled = 1;
        n++;
        if (*nnow < max && __sync_bool_compare_and_swap(&h->claimed, 0, 1)) {
            afd_async_done_t *d = &now[(*nnow)++];
            h->cancel_done = 1;
            d->event = h->event; d->apc = h->apc; d->apc_ctx = h->apc_ctx; d->iosb = h->iosb;
            d->port = h->port; d->key = h->key; d->origin_tid = h->origin_tid;
            d->progress = h->progress;
            d->data = h->slot_b < 0;
        } else (*busy)++;
    }
    return n;
}

/* a cancelled request its helper is completing: wait until the helper has written the completion
 * and unregistered it (it does that in this order).  Bounded; never holds afd_lock while waiting. */
static void afd_async_wait_cancelled(int slot, void *iosb)
{
    uint64_t t0 = myos_timer_get_monotonic_us();
    for (;;) {
        int left = 0;
        afd_lock();
        for (int i = 0; i < AFD_MAX_ASYNC; i++) {
            afd_async_hdr_t *h = afd_async_reqs[i];
            if (afd_async_match(h, slot, iosb) && h->cancelled && !h->cancel_done) left++;
        }
        afd_unlock();
        if (!left || myos_timer_get_monotonic_us() - t0 > 300000) return;
        myos_sleep(1);
    }
}

/* thread rundown (ntdll_afd_thread_rundown): afd_async_cancel_locked / afd_async_wait_cancelled for the
 * requests a thread issued on sockets not bound to a completion port */
static int afd_async_cancel_tid_locked(int tid, afd_async_done_t *now, int max, int *nnow, int *busy)
{
    int n = 0;
    for (int i = 0; i < AFD_MAX_ASYNC; i++) {
        afd_async_hdr_t *h = afd_async_reqs[i];
        if (!h || h->origin_tid != tid || h->port || h->cancelled) continue;
        if (*nnow >= max) break;                 /* the next batch takes the rest */
        h->cancelled = 1;
        n++;
        if (__sync_bool_compare_and_swap(&h->claimed, 0, 1)) {
            afd_async_done_t *d = &now[(*nnow)++];
            h->cancel_done = 1;
            d->event = h->event; d->apc = h->apc; d->apc_ctx = h->apc_ctx; d->iosb = h->iosb;
            d->port = h->port; d->key = h->key; d->origin_tid = h->origin_tid;
            d->progress = h->progress;
        } else (*busy)++;
    }
    return n;
}
static void afd_async_wait_cancelled_tid(int tid)
{
    uint64_t t0 = myos_timer_get_monotonic_us();
    for (;;) {
        int left = 0;
        afd_lock();
        for (int i = 0; i < AFD_MAX_ASYNC; i++) {
            afd_async_hdr_t *h = afd_async_reqs[i];
            if (h && h->origin_tid == tid && !h->port && h->cancelled && !h->cancel_done) left++;
        }
        afd_unlock();
        if (!left || myos_timer_get_monotonic_us() - t0 > 300000) return;
        myos_sleep(1);
    }
}

/* the helper's claim: it may now use the caller's buffers and must complete the request */
static int afd_async_claim(afd_async_hdr_t *h)   { return __sync_bool_compare_and_swap(&h->claimed, 0, 1); }
static void afd_async_release(afd_async_hdr_t *h) { __sync_synchronize(); h->claimed = 0; }

/* wait for `want` (AFD_POLL_*) on s; -1 when the request was cancelled.  The kernel poll blocks
 * (pollev = MYOS_POLL_IN / OUT, 100 ms slices to see a cancel) instead of waking every tick. */
static int afd_async_wait(afd_async_hdr_t *h, afd_socket_t *s, int want, int pollev)
{
    for (;;) {
        int f, fd;
        if (h->cancelled) return -1;
        f = afd_current_flags(s, NULL);
        if (f & (want | AFD_POLL_HUP | AFD_POLL_RESET)) return f;
        fd = s->fd;
        if (fd < 0) { myos_sleep(1); continue; }
        afd_poll_fd(fd, pollev, 100);
    }
}

typedef struct {
    afd_async_hdr_t hdr;                /* first: registered for cancellation */
    int listener, acceptor;             /* afd slots */
    uint8_t *out; ULONG out_len;
    unsigned int recv_len, local_len;
    HANDLE event; void *apc; PVOID apc_ctx; void *iosb;
    HANDLE port; ULONG_PTR key;         /* the listener's completion port (asynchronous completion) */
    int origin_tid;                     /* the thread that issued it: its APC goes there */
    int mine;                           /* the claim is this request's own (it completes itself) */
} afd_accept_into_ctx_t;

static int afd_accept_wait(afd_accept_into_ctx_t *c, afd_socket_t *s, int want)
{
    return afd_async_wait(&c->hdr, s, want, MYOS_POLL_IN);
}

static NTSTATUS afd_accept_into_work(afd_accept_into_ctx_t *c, ULONG_PTR *info)
{
    afd_socket_t *ls = &afd_sockets[c->listener];
    afd_socket_t *as = &afd_sockets[c->acceptor];
    myos_sockaddr_t a;
    int f, nfd;
    unsigned int remote_len;

    *info = 0;
    if (!ls->used || ls->fd < 0 || !as->used) return STATUS_INVALID_HANDLE;
    if (c->out_len < c->recv_len + c->local_len) return STATUS_INVALID_PARAMETER;
    remote_len = c->out_len - c->recv_len - c->local_len;

    f = afd_accept_wait(c, ls, AFD_POLL_ACCEPT);
    if (f < 0) return STATUS_CANCELLED;
    if (!afd_async_claim(&c->hdr)) return STATUS_CANCELLED;   /* a cancel completed it meanwhile */
    c->mine = 1;
    if (!(f & AFD_POLL_ACCEPT)) return STATUS_CONNECTION_RESET;
    nfd = myos_net_accept(ls->fd);
    if (nfd < 0) return STATUS_CONNECTION_RESET;
    ls->accept_armed = 1;

    {   /* the acceptor's own socket gives way to the connection (it may be in the poller's set) */
        int old;
        afd_lock();
        old = as->fd;
        as->fd = nfd;
        afd_release_fd(old);
    }
    as->family = ls->family; as->type = ls->type; as->protocol = ls->protocol; as->v6only = ls->v6only;
    as->bound = 1; as->connected = 1; as->listening = 0;
    as->shutdown_recv = as->shutdown_send = 0;
    as->connect_time_us = myos_timer_get_monotonic_us();
    if (as->nonblock) myos_net_setopt(as->fd, MYOS_SOCKOPT_NONBLOCK, 1);

    if (c->recv_len) {
        int r = 0;
        f = afd_accept_wait(c, as, AFD_POLL_READ);
        if (f < 0) return STATUS_CANCELLED;
        if (f & AFD_POLL_READ) {
            for (int tries = 0; tries < 200; tries++) {
                r = myos_net_recv(as->fd, c->out, (uint16_t)(c->recv_len > 65535 ? 65535 : c->recv_len));
                if (r != 0) break;
                myos_sleep(1);
            }
        }
        if (r > 0) *info = (ULONG_PTR)r;
    }

    if (c->local_len >= sizeof(int) + 4) {
        uint8_t *p = c->out + c->recv_len;
        int n = 0;
        memset(&a, 0, sizeof(a));
        if (myos_net_getsockname(as->fd, &a) == 0)
            n = ws_sockaddr_from_myos(&a, as->family, p + sizeof(int), (int)(c->local_len - sizeof(int)));
        *(int *)p = n > 0 ? n : 0;
    }
    if (remote_len >= sizeof(int) + 4) {
        uint8_t *p = c->out + c->recv_len + c->local_len;
        int n = 0;
        memset(&a, 0, sizeof(a));
        if (myos_net_getpeername(as->fd, &a) == 0)
            n = ws_sockaddr_from_myos(&a, as->family, p + sizeof(int), (int)(remote_len - sizeof(int)));
        *(int *)p = n > 0 ? n : 0;
    }
    return STATUS_SUCCESS;
}

static void afd_accept_into_thread(void *arg)
{
    afd_accept_into_ctx_t *c = (afd_accept_into_ctx_t *)arg;
    ULONG_PTR info = 0;
    NTSTATUS st = afd_accept_into_work(c, &info);
    if (!c->mine && afd_async_claim(&c->hdr)) c->mine = 1;   /* failed before its claim: still ours */
    if (c->mine) {   /* else a cancel completed it - nothing of the caller's may be touched */
        afd_complete(c->event, c->apc, c->apc_ctx, c->iosb, st, info, c->origin_tid);
        /* an asynchronous completion always reaches the completion port (FILE_SKIP_COMPLETION_PORT_ON_
         * SUCCESS is about synchronous ones): libuv waits for nothing else - no event in its OVERLAPPED */
        if (c->port && c->apc_ctx) NtSetIoCompletion(c->port, c->key, (ULONG_PTR)c->apc_ctx, st, (ULONG)info);
    }
    afd_async_unregister(&c->hdr);      /* after the completion: a cancel waits for it */
    myos_free(c);
    myos_thread_exit(0);
}

/* ---- Overlapped WSARecv / WSASend that cannot finish at once -------------
 * Windows never fails an overlapped request with WSAEWOULDBLOCK (Wine: sock_recv / sock_send
 * with force_async): it pends and completes later - an overlapped stream send only when all of
 * its data is out.  libuv (Node.js, Bun = claude.exe) depends on it: every TCP read is an
 * overlapped zero-byte WSARecv that pends until data arrives (it failed with EAGAIN at once).
 * A helper thread finishes the request like AcceptEx: IOSB, event, APC, completion packet. */
typedef struct {
    afd_async_hdr_t hdr;                /* first: registered for cancellation */
    int slot, is_send;
    unsigned int ws_flags;              /* recv: AFD_MSG_* */
    void *addr; int *addr_len;          /* recv: source address (the caller's, valid until completion) */
    WSABUF_AFD *control;                /* recv: WSARecvMsg control buffer */
    const void *dst; unsigned int dst_len;   /* send: destination of a datagram (-> dst_buf) */
    unsigned char dst_buf[128];
    ULONG_PTR done;                     /* send: bytes already sent */
    HANDLE event; void *apc; PVOID apc_ctx;
    HANDLE port; ULONG_PTR key;
    int origin_tid;                     /* the thread that issued it: its APC goes there */
    unsigned int count, cur;
    WSABUF_AFD bufs[1];                 /* `count` entries; the data buffers are the caller's */
} afd_async_rw_t;

static void afd_rw_advance(afd_async_rw_t *c, ULONG_PTR n)
{
    while (c->cur < c->count && (n || !c->bufs[c->cur].len)) {
        if (n >= c->bufs[c->cur].len) { n -= c->bufs[c->cur].len; c->cur++; }
        else { c->bufs[c->cur].buf += n; c->bufs[c->cur].len -= (ULONG)n; n = 0; }
    }
}

static void afd_rw_thread(void *arg)
{
    afd_async_rw_t *c = (afd_async_rw_t *)arg;
    afd_socket_t *s = &afd_sockets[c->slot];
    NTSTATUS st = STATUS_CANCELLED;
    ULONG_PTR info = 0;
    int mine = 0;                       /* holding the claim: this thread completes the request */

    for (;;) {
        int f = afd_async_wait(&c->hdr, s, c->is_send ? AFD_POLL_WRITE : AFD_POLL_READ,
                               c->is_send ? MYOS_POLL_OUT : MYOS_POLL_IN);
        if (f < 0) break;                               /* cancelled */
        /* the caller's buffers only with the claim: a cancel that took it has completed the
         * request, and the caller may have freed them */
        if (!afd_async_claim(&c->hdr)) break;
        mine = 1;
        if (c->is_send) {
            ULONG_PTR sent = 0;
            st = afd_do_send(s, c->bufs + c->cur, c->count - c->cur, c->dst, c->dst_len, &sent);
            if (st == STATUS_DEVICE_NOT_READY) { afd_async_release(&c->hdr); mine = 0; myos_sleep(1); continue; }
            c->done += sent;
            c->hdr.progress = c->done;
            info = c->done;
            if (st != STATUS_SUCCESS) break;
            afd_rw_advance(c, sent);
            if (c->cur >= c->count || s->type != WS_SOCK_STREAM) break;
            afd_async_release(&c->hdr); mine = 0;       /* waiting for room again: cancellable */
            if (!sent) myos_sleep(1);
            continue;
        }
        st = afd_do_recv(s, c->bufs, c->count, c->ws_flags | AFD_MSG_NOWAIT, c->addr, c->addr_len, &info);
        if (st != STATUS_DEVICE_NOT_READY) break;
        afd_async_release(&c->hdr); mine = 0;
        myos_sleep(1);                  /* readable, but nothing to take (another reader): no spin */
    }
    if (!mine && afd_async_claim(&c->hdr)) {           /* cancelled, and no cancel completed it */
        mine = 1;
        st = STATUS_CANCELLED;
        info = c->done;
    }
    if (!mine) {                        /* a cancel completed it: only the context is left */
        afd_async_unregister(&c->hdr);
        myos_free(c);
        myos_thread_exit(0);
        return;
    }
    if (!c->is_send && st == STATUS_SUCCESS) {
        /* lpFlags is NOT written here.  The flags variable of an overlapped WSARecv is usually a
         * local of a caller that returned long ago (libuv's uv__tcp_queue_read: `DWORD flags` on its
         * stack); Windows reports the flags of an overlapped receive through WSAGetOverlappedResult,
         * Wine's try_recv only ORs MSG_CTRUNC into them.  Writing 0 here zeroed a DWORD of the main
         * thread's stack whenever a Node/Bun socket received data - on the 8-CPU Surface it landed
         * in the live frame of node::fs::AfterStat (low half of a Context handle -> NULL, access
         * violation in FSReqAfterScope's destructor, "npm install -g" died every time). */
        if (c->control) c->control->len = 0;
        s->read_armed = 1;
        afd_poller_kick();
    }
    afd_complete(c->event, c->apc, c->apc_ctx, c->hdr.iosb, st, info, c->origin_tid);
    if (c->port && c->apc_ctx) NtSetIoCompletion(c->port, c->key, (ULONG_PTR)c->apc_ctx, st, (ULONG)info);
    afd_async_unregister(&c->hdr);      /* after the completion: a cancel waits for it */
    myos_free(c);
    myos_thread_exit(0);
}

/* Hand an overlapped request that would block to a helper thread.  `bufs` (64-bit layout,
 * count entries) is copied; the request continues after `done` bytes (sends).  Returns
 * STATUS_PENDING, or an error when no thread could be made. */
static NTSTATUS afd_rw_go_async(afd_socket_t *s, int is_send, WSABUF_AFD *bufs, unsigned int count,
                                ULONG_PTR done, HANDLE Event, void *ApcRoutine, PVOID ApcContext,
                                void *IoStatusBlock, afd_async_rw_t **out)
{
    afd_async_rw_t *c = (afd_async_rw_t *)ntdll_myos_zalloc(sizeof(*c) + (count ? count - 1 : 0) * sizeof(WSABUF_AFD));
    if (!c) return STATUS_NO_MEMORY;
    for (unsigned int i = 0; i < count; i++) c->bufs[i] = bufs[i];
    c->count = count;
    c->slot = (int)(s - afd_sockets);
    c->is_send = is_send;
    c->done = done;
    if (is_send) afd_rw_advance(c, done);
    c->event = Event; c->apc = ApcRoutine; c->apc_ctx = ApcContext;
    c->origin_tid = (int)myos_thread_self();
    c->port = s->completion_port; c->key = s->completion_key;
    /* what a cancel needs to complete it itself (afd_async_cancel_locked) */
    c->hdr.event = Event; c->hdr.apc = ApcRoutine; c->hdr.apc_ctx = ApcContext;
    c->hdr.port = c->port; c->hdr.key = c->key; c->hdr.origin_tid = c->origin_tid;
    c->hdr.progress = done;
    c->hdr.slot_a = c->slot; c->hdr.slot_b = -1;
    c->hdr.iosb = myos_iosb_async_ptr(IoStatusBlock);   /* WoW64: the caller's own 32-bit block */
    *out = c;
    return STATUS_PENDING;
}

static NTSTATUS afd_rw_start(afd_async_rw_t *c, void *IoStatusBlock)
{
    if (!afd_async_register(&c->hdr)) { myos_free(c); return STATUS_INSUFFICIENT_RESOURCES; }
    /* PENDING before the thread exists (it may finish at once on another CPU) */
    if (IoStatusBlock && !((uintptr_t)myos_iosb_async_ptr(IoStatusBlock) & 1))
        ((AFD_IO_STATUS_BLOCK *)IoStatusBlock)->Status = STATUS_PENDING;
    if (myos_thread_create(afd_rw_thread, c, 64 * 1024) < 0) {
        afd_async_unregister(&c->hdr);
        myos_free(c);
        return STATUS_NO_MEMORY;
    }
    return STATUS_PENDING;
}

/* ---- ConnectEx ------------------------------------------------------------
 * Overlapped: the request stays pending while the kernel connects and completes with its result, after the data
 * the caller gave along has been sent.  libuv (Node.js, Bun = claude.exe) makes every TCP connection this way. */
typedef struct {
    afd_async_hdr_t hdr;                /* first: registered for cancellation */
    int slot;
    unsigned int len;
    char data[1];
} afd_connect_ctx_t;

static void afd_connect_thread(void *arg)
{
    afd_connect_ctx_t *c = (afd_connect_ctx_t *)arg;
    afd_socket_t *s = &afd_sockets[c->slot];
    NTSTATUS st = STATUS_CANCELLED;
    ULONG_PTR info = 0;
    int f = afd_async_wait(&c->hdr, s, AFD_POLL_CONNECT | AFD_POLL_CONNECT_ERR, MYOS_POLL_OUT);

    if (afd_async_claim(&c->hdr)) {
        if (f >= 0) {
            st = s->connect_err ? s->connect_err : STATUS_SUCCESS;
            if (!st && c->len) {
                WSABUF_AFD b;
                b.len = c->len;
                b.buf = c->data;
                st = afd_do_send(s, &b, 1, NULL, 0, &info);
                if (st == STATUS_DEVICE_NOT_READY) st = STATUS_SUCCESS;     /* nothing sent yet: 0 bytes */
            }
        }
        afd_complete(c->hdr.event, c->hdr.apc, c->hdr.apc_ctx, c->hdr.iosb, st, info, c->hdr.origin_tid);
        if (c->hdr.port && c->hdr.apc_ctx) NtSetIoCompletion(c->hdr.port, c->hdr.key, (ULONG_PTR)c->hdr.apc_ctx, st, (ULONG)info);
    }
    afd_async_unregister(&c->hdr);      /* after the completion: a cancel waits for it */
    myos_free(c);
    myos_thread_exit(0);
}

static NTSTATUS afd_connect_go_async(afd_socket_t *s, const void *data, unsigned int len, HANDLE Event, void *ApcRoutine,
                                     PVOID ApcContext, void *IoStatusBlock)
{
    afd_connect_ctx_t *c = (afd_connect_ctx_t *)ntdll_myos_zalloc(sizeof(*c) + len);
    if (!c) return STATUS_NO_MEMORY;
    c->slot = (int)(s - afd_sockets);
    c->len = len;
    if (len) memcpy(c->data, data, len);
    c->hdr.slot_a = c->slot; c->hdr.slot_b = -1;
    c->hdr.iosb = myos_iosb_async_ptr(IoStatusBlock);   /* WoW64: the caller's own 32-bit block */
    c->hdr.event = Event; c->hdr.apc = ApcRoutine; c->hdr.apc_ctx = ApcContext;
    c->hdr.port = s->completion_port; c->hdr.key = s->completion_key;
    c->hdr.origin_tid = (int)myos_thread_self();
    if (!afd_async_register(&c->hdr)) { myos_free(c); return STATUS_INSUFFICIENT_RESOURCES; }
    /* PENDING before the thread exists (it may finish at once on another CPU) */
    if (IoStatusBlock && !((uintptr_t)myos_iosb_async_ptr(IoStatusBlock) & 1))
        ((AFD_IO_STATUS_BLOCK *)IoStatusBlock)->Status = STATUS_PENDING;
    if (myos_thread_create(afd_connect_thread, c, 64 * 1024) < 0) {
        afd_async_unregister(&c->hdr);
        myos_free(c);
        return STATUS_NO_MEMORY;
    }
    return STATUS_PENDING;
}

/* ---- TransmitFile (IOCTL_AFD_WINE_TRANSMIT) ----------------------------- */
extern int ntdll_get_fd_from_handle(HANDLE handle);

static NTSTATUS afd_send_all(afd_socket_t *s, const void *data, ULONG len, ULONG_PTR *sent_total)
{
    while (len) {
        WSABUF_AFD b = { len, (char *)data };
        ULONG_PTR sent = 0;
        NTSTATUS st = afd_do_send(s, &b, 1, NULL, 0, &sent);
        if (st != STATUS_SUCCESS) return st;
        if (!sent) return STATUS_CONNECTION_RESET;
        *sent_total += sent;
        data = (const char *)data + sent;
        len -= (ULONG)sent;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS afd_do_transmit(afd_socket_t *s, const struct afd_transmit_params *tp, ULONG_PTR *info)
{
    NTSTATUS st = STATUS_SUCCESS;
    *info = 0;
    if (s->fd < 0) return STATUS_INVALID_HANDLE;
    if (!s->connected) return STATUS_INVALID_CONNECTION;

    if (tp->head_ptr && tp->head_len)
        if ((st = afd_send_all(s, (const void *)(uintptr_t)tp->head_ptr, tp->head_len, info))) return st;

    if (tp->file) {
        int fd = ntdll_get_fd_from_handle((HANDLE)(uintptr_t)tp->file);
        char *chunk;
        uint64_t remaining = tp->file_len ? tp->file_len : ~0ULL;
        if (fd < 0) return STATUS_INVALID_HANDLE;
        if (tp->offset != -2LL /* FILE_USE_FILE_POINTER_POSITION */ && tp->offset >= 0) {
            if (tp->offset > 0x7fffffffLL) return STATUS_INVALID_PARAMETER;
            if (myos_fseek(fd, (int)tp->offset, 0) < 0) return STATUS_INVALID_PARAMETER;
        }
        chunk = (char *)myos_alloc(16384);
        if (!chunk) return STATUS_NO_MEMORY;
        while (remaining) {
            unsigned int want = remaining > 16384 ? 16384 : (unsigned int)remaining;
            int n = myos_fread(fd, (unsigned char *)chunk, want);
            if (n <= 0) break;
            st = afd_send_all(s, chunk, (ULONG)n, info);
            if (st != STATUS_SUCCESS) break;
            remaining -= (uint64_t)n;
        }
        myos_free(chunk);
        if (st != STATUS_SUCCESS) return st;
    }

    if (tp->tail_ptr && tp->tail_len)
        if ((st = afd_send_all(s, (const void *)(uintptr_t)tp->tail_ptr, tp->tail_len, info))) return st;

    if (tp->flags & 0x01 /* TF_DISCONNECT */) {
        s->shutdown_send = 1;
        if (!(tp->flags & 0x02 /* TF_REUSE_SOCKET */)) {
            int old;
            afd_lock();
            old = s->fd;
            s->fd = -1;
            s->connected = 0;
            afd_release_fd(old);
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS ntdll_afd_ioctl(HANDLE FileHandle, HANDLE Event, void *ApcRoutine, PVOID ApcContext,
                         void *IoStatusBlock, ULONG code,
                         PVOID in, ULONG in_len, PVOID out, ULONG out_len)
{
    afd_socket_t *s = afd_from_handle(FileHandle);
    NTSTATUS status = STATUS_NOT_SUPPORTED;
    ULONG_PTR info = 0;
    int val;

    /* NT clears the caller's event when the request is issued (Wine's ws2_32 uses a manual-reset
     * per-thread event and relies on this: a stale signal made the next async poll's wait return
     * at once, ws2_32 read STATUS_PENDING, freed the poll buffer -> heap corruption) */
    if (Event) NtResetEvent(Event, NULL);
    if (!s) return afd_complete(Event, ApcRoutine, ApcContext, IoStatusBlock, STATUS_INVALID_HANDLE, 0, 0);

    switch (code) {
    case IOCTL_AFD_BIND: {
        const uint8_t *p = (const uint8_t *)in;
        myos_sockaddr_t a;
        if (!in || in_len < 4 + 4) { status = STATUS_INVALID_PARAMETER; break; }
        if (s->fd < 0) { status = STATUS_INVALID_HANDLE; break; }
        if (ws_sockaddr_to_myos(p + 4, (int)in_len - 4, &a) < 0) { status = STATUS_INVALID_ADDRESS_COMPONENT; break; }
        if (s->bound) { status = STATUS_INVALID_PARAMETER; break; }                                   /* WSAEINVAL */
        switch (myos_net_bind_addr(s->fd, &a)) {                                                      /* measured: probe bindtab */
        case 0:  status = STATUS_SUCCESS; break;
        case -2: status = STATUS_SHARING_VIOLATION; break;                                            /* WSAEADDRINUSE */
        case -3: status = STATUS_ACCESS_DENIED; break;                                                /* WSAEACCES */
        case -4: status = STATUS_INVALID_ADDRESS_COMPONENT; break;                                    /* WSAEADDRNOTAVAIL */
        default: status = STATUS_INVALID_PARAMETER; break;
        }
        if (status != STATUS_SUCCESS) break;
        s->bound = 1;
        s->bound_addr = a;
        if (out && out_len) {
            myos_sockaddr_t local;
            memset(&local, 0, sizeof(local));
            if (myos_net_getsockname(s->fd, &local) < 0) { local.family = a.family; local.port = a.port; local.v4 = a.v4; }
            afd_fix_local(s, &local);
            {
                int n = ws_sockaddr_from_myos(&local, s->family, out, (int)out_len);
                if (n > 0) info = (ULONG_PTR)n;
            }
        }
        status = STATUS_SUCCESS;
        break;
    }
    case IOCTL_AFD_GETSOCKNAME: {
        myos_sockaddr_t local;
        int n;
        if (s->fd < 0) { status = STATUS_INVALID_HANDLE; break; }
        if (!s->bound && !s->connected) { status = STATUS_INVALID_PARAMETER; break; }                 /* it has no name yet: WSAEINVAL */
        memset(&local, 0, sizeof(local));
        if (myos_net_getsockname(s->fd, &local) < 0) {
            local.family = (s->family == WS_AF_INET6) ? MYOS_AF_INET6 : MYOS_AF_INET;
        }
        afd_fix_local(s, &local);
        n = ws_sockaddr_from_myos(&local, s->family, out, (int)out_len);
        if (n < 0) { status = STATUS_BUFFER_TOO_SMALL; break; }
        info = (ULONG_PTR)n;
        status = STATUS_SUCCESS;
        break;
    }
    case IOCTL_AFD_LISTEN: {
        const struct afd_listen_params *lp = (const struct afd_listen_params *)in;
        int backlog = (in && in_len >= sizeof(*lp)) ? lp->backlog : 5;
        if (s->fd < 0) { status = STATUS_INVALID_HANDLE; break; }
        if (s->type != WS_SOCK_STREAM) { status = STATUS_NOT_SUPPORTED; break; }
        if (!s->bound && myos_net_bind(s->fd, 0) == 0) afd_bound_to_any(s);
        if (myos_net_listen(s->fd, backlog) < 0) { status = STATUS_INVALID_PARAMETER; break; }
        s->listening = 1;
        status = STATUS_SUCCESS;
        break;
    }
    case IOCTL_AFD_EVENT_SELECT: {
        const struct afd_event_select_params_64 *ep = (const struct afd_event_select_params_64 *)in;
        struct afd_event_select_params_64 ep64;
        if (afd_wow64()) {
            const struct afd_event_select_params_32 *ep32 = (const struct afd_event_select_params_32 *)in;
            if (!in || in_len < sizeof(*ep32)) { status = STATUS_INVALID_PARAMETER; break; }
            ep64.event = ep32->event;
            ep64.mask = ep32->mask;
            ep = &ep64;
        }
        else if (!in || in_len < sizeof(*ep)) { status = STATUS_INVALID_PARAMETER; break; }
        s->sel_event = (HANDLE)(uintptr_t)ep->event;
        s->sel_mask = ep->mask;
        s->msg_window = 0;
        s->pending_flags = 0;
        if (s->sel_event && s->sel_mask) {
            s->nonblock = 1;
            if (s->fd >= 0) myos_net_setopt(s->fd, MYOS_SOCKOPT_NONBLOCK, 1);
            NtResetEvent(s->sel_event, NULL);
            /* WSAEventSelect clears the event record but re-arms every event, and a condition that
             * already holds is recorded at once (Windows: "network events persist"; Wine resets
             * reported_events).  Before, an FD_READ the poller had already reported (and that the
             * reset above threw away) left read_armed at 0: data that was waiting when the program
             * selected again never raised an event - Gradle's launcher/daemon handshake hung on
             * loopback with 4361 bytes unread. */
            s->read_armed = s->accept_armed = s->write_armed = 1;
            s->close_reported = 0;
            if (s->fd >= 0) {
                int level = afd_current_flags(s, NULL);
                int ev = afd_edge_events(s, level, s->sel_mask);
                if (ev) { s->pending_flags |= ev; NtSetEvent(s->sel_event, NULL); }
            }
            afd_ensure_poller(); afd_poller_kick();
        }
        status = STATUS_SUCCESS;
        break;
    }
    case IOCTL_AFD_GET_EVENTS: {
        struct afd_get_events_params *gp = (struct afd_get_events_params *)out;
        HANDLE ev = (HANDLE)in;
        int level, events;
        if (!out || out_len < sizeof(*gp)) { status = STATUS_BUFFER_TOO_SMALL; break; }
        level = afd_current_flags(s, NULL);
        events = s->pending_flags | afd_edge_events(s, level, s->sel_mask ? s->sel_mask : 0x1ff);
        s->pending_flags = 0;
        memset(gp, 0, sizeof(*gp));
        gp->flags = events;
        if (events & AFD_POLL_CONNECT_ERR) gp->status[AFD_POLL_BIT_CONNECT_ERR] = (int)s->connect_err;
        if (events & AFD_POLL_RESET) gp->status[AFD_POLL_BIT_RESET] = (int)STATUS_CONNECTION_RESET;
        if (ev) NtResetEvent(ev, NULL);
        else if (s->sel_event) NtResetEvent(s->sel_event, NULL);
        info = sizeof(*gp);
        status = STATUS_SUCCESS;
        break;
    }
    case IOCTL_AFD_POLL:
        if (afd_wow64()) {
            /* 32-bit layout: poll on a 64-bit copy; an asynchronous request owns the copy and
             * its completion writes the caller's buffer (afd_pending_finish) */
            struct afd_poll_params_32 *p32 = (struct afd_poll_params_32 *)in;
            struct afd_poll_params_64 *p64;
            ULONG len64;
            if (!in || in_len < offsetof(struct afd_poll_params_32, sockets) || p32->count > 4096 ||
                in_len < offsetof(struct afd_poll_params_32, sockets) + p32->count * sizeof(p32->sockets[0])) {
                status = STATUS_INVALID_PARAMETER;
                break;
            }
            len64 = offsetof(struct afd_poll_params_64, sockets) + p32->count * sizeof(p64->sockets[0]);
            p64 = (struct afd_poll_params_64 *)myos_alloc(len64 + sizeof(p64->sockets[0]));
            if (!p64) { status = STATUS_NO_MEMORY; break; }
            p64->timeout = p32->timeout;
            p64->count = p32->count;
            p64->exclusive = p32->exclusive;
            for (unsigned int i = 0; i < p32->count; i++) {
                p64->sockets[i].socket = p32->sockets[i].socket;
                p64->sockets[i].flags = p32->sockets[i].flags;
                p64->sockets[i].status = p32->sockets[i].status;
            }
            status = afd_poll_async(FileHandle, Event, ApcRoutine, ApcContext, IoStatusBlock, p64, len64, &info, p32);
            if (status == STATUS_PENDING) return STATUS_PENDING;
            if (status == STATUS_SUCCESS) info = afd_poll_out32(p64, p32);
            myos_free(p64);
            break;
        }
        status = afd_poll_async(FileHandle, Event, ApcRoutine, ApcContext, IoStatusBlock,
                                (struct afd_poll_params_64 *)in, in_len, &info, NULL);
        if (status == STATUS_PENDING) return STATUS_PENDING;
        break;
    /* the device's own receive calls: libuv (Node.js) receives every datagram with them.  On a non-blocking socket they
     * pend all the same when they are overlapped; until 2026-12-25 they answered "would block" and Node had no UDP at all. */
    case IOCTL_AFD_RECV:
    case IOCTL_AFD_RECV_DATAGRAM: {
        const int dgram = code == IOCTL_AFD_RECV_DATAGRAM;
        const struct afd_recv_params *rp = (const struct afd_recv_params *)in;
        struct afd_recv_params rp64;
        WSABUF_AFD sb[8], *bufs;
        afd_async_rw_t *ac = NULL;
        void *addr = NULL;
        int *addr_len = NULL;
        if (dgram && in_len < (afd_wow64() ? sizeof(struct afd_recv_datagram_params_32) : sizeof(struct afd_recv_datagram_params))) { status = STATUS_INVALID_PARAMETER; break; }
        if (dgram && in && afd_wow64()) {
            addr = (void *)(uintptr_t)((const struct afd_recv_datagram_params_32 *)in)->addr;
            addr_len = (int *)(uintptr_t)((const struct afd_recv_datagram_params_32 *)in)->addr_len;
        } else if (dgram && in) {
            addr = ((const struct afd_recv_datagram_params *)in)->addr;
            addr_len = ((const struct afd_recv_datagram_params *)in)->addr_len;
        }
        if (afd_wow64()) {
            const struct afd_recv_params_32 *rp32 = (const struct afd_recv_params_32 *)in;
            if (!in || in_len < sizeof(*rp32)) { status = STATUS_INVALID_PARAMETER; break; }
            rp64.buffers = (const void *)(uintptr_t)rp32->buffers;
            rp64.count = rp32->count;
            rp64.recv_flags = rp32->recv_flags;
            rp64.msg_flags = rp32->msg_flags;
            rp = &rp64;
        }
        else if (!in || in_len < sizeof(*rp)) { status = STATUS_INVALID_PARAMETER; break; }
        bufs = afd_bufs_in(rp->buffers, rp->count, sb, 8);
        if (!bufs && rp->buffers) { status = STATUS_NO_MEMORY; break; }
        status = afd_do_recv(s, bufs, rp->count, (unsigned int)rp->msg_flags | (rp->recv_flags & AFD_RECV_FORCE_ASYNC ? AFD_MSG_NOWAIT : 0),
                             addr, addr_len, &info);
        if (status == STATUS_DEVICE_NOT_READY && (rp->recv_flags & AFD_RECV_FORCE_ASYNC))
            status = afd_rw_go_async(s, 0, bufs, rp->count, 0, Event, ApcRoutine, ApcContext, IoStatusBlock, &ac);
        afd_bufs_done(bufs, rp->buffers, sb);
        if (ac) {
            ac->ws_flags = (unsigned int)rp->msg_flags;
            ac->addr = addr;
            ac->addr_len = addr_len;
            status = afd_rw_start(ac, IoStatusBlock);
            if (status == STATUS_PENDING) return STATUS_PENDING;
            break;
        }
        s->read_armed = 1;              /* recv re-enables FD_READ, like AFD_WINE_RECVMSG */
        afd_poller_kick();
        break;
    }
    default:
        if (!WINE_AFD_IS_WINE_IOC(code)) { status = STATUS_INVALID_DEVICE_REQUEST; break; }
        val = 0;
        switch (WINE_AFD_IOC_INDEX(code)) {
        case AFD_WINE_CREATE: {
            const struct afd_create_params *cp = (const struct afd_create_params *)in;
            int mfamily, mtype;
            if (!in || in_len < sizeof(*cp)) { status = STATUS_INVALID_PARAMETER; break; }
            if (s->fd >= 0) { status = STATUS_INVALID_PARAMETER; break; }
            if (cp->family == WS_AF_INET) mfamily = MYOS_AF_INET;
            else if (cp->family == WS_AF_INET6) mfamily = MYOS_AF_INET6;
            else { status = STATUS_NOT_SUPPORTED; break; }
            if (cp->type == WS_SOCK_STREAM) mtype = MYOS_SOCK_TCP;
            else if (cp->type == WS_SOCK_DGRAM) mtype = MYOS_SOCK_UDP;
            else if (cp->type == WS_SOCK_RAW) { status = STATUS_ACCESS_DENIED; break; }
            else { status = STATUS_NOT_SUPPORTED; break; }
            s->fd = myos_net_socket2(mfamily, mtype);
            if (s->fd < 0) { status = STATUS_NO_MEMORY; break; }
            s->family = cp->family;
            s->v6only = cp->family == WS_AF_INET6;                                                    /* Windows' default */
            s->type = cp->type;
            s->protocol = cp->protocol ? cp->protocol : (cp->type == WS_SOCK_STREAM ? WS_IPPROTO_TCP : WS_IPPROTO_UDP);
            status = STATUS_SUCCESS;
            break;
        }
        case AFD_WINE_ACCEPT: {
            ULONG h = 0;
            if (!out || out_len < sizeof(ULONG)) { status = STATUS_BUFFER_TOO_SMALL; break; }
            status = afd_do_accept(s, &h);
            if (status == STATUS_SUCCESS) { *(ULONG *)out = h; info = sizeof(ULONG); }
            break;
        }
        case AFD_WINE_ACCEPT_INTO: {
            const struct afd_accept_into_params *ap = (const struct afd_accept_into_params *)in;
            afd_socket_t *as;
            afd_accept_into_ctx_t *c;
            if (!in || in_len < sizeof(*ap) || !out) { status = STATUS_INVALID_PARAMETER; break; }
            as = afd_from_handle((HANDLE)(uintptr_t)ap->accept_handle);
            if (!as) { status = STATUS_INVALID_HANDLE; break; }
            if (!s->listening) { status = STATUS_INVALID_PARAMETER; break; }
            c = (afd_accept_into_ctx_t *)ntdll_myos_zalloc(sizeof(*c));
            if (!c) { status = STATUS_NO_MEMORY; break; }
            c->listener = (int)(s - afd_sockets); c->acceptor = (int)(as - afd_sockets);
            c->out = (uint8_t *)out; c->out_len = out_len;
            c->recv_len = ap->recv_len; c->local_len = ap->local_len;
            c->event = Event; c->apc = ApcRoutine; c->apc_ctx = ApcContext;
            c->iosb = myos_iosb_async_ptr(IoStatusBlock);   /* WoW64: the caller's own 32-bit block */
            c->origin_tid = (int)myos_thread_self();
            if (afd_current_flags(s, NULL) & AFD_POLL_ACCEPT) {
                status = afd_accept_into_work(c, &info);   /* connection already pending: inline */
                myos_free(c);
                break;
            }
            c->port = s->completion_port; c->key = s->completion_key;
            c->hdr.slot_a = c->listener; c->hdr.slot_b = c->acceptor; c->hdr.iosb = c->iosb;
            /* what a cancel needs to complete it itself (afd_async_cancel_locked) */
            c->hdr.event = Event; c->hdr.apc = ApcRoutine; c->hdr.apc_ctx = ApcContext;
            c->hdr.port = c->port; c->hdr.key = c->key; c->hdr.origin_tid = c->origin_tid;
            if (!afd_async_register(&c->hdr)) {
                myos_free(c);
                status = STATUS_INSUFFICIENT_RESOURCES;
                break;
            }
            /* completed later by the helper thread (IOSB + event + completion port); the temporary
             * block of a 32-bit caller stays as wow64.dll passed it (cf. myos_iosb_async_pending).
             * PENDING goes in BEFORE the thread exists: on another CPU it may finish at once, and a
             * PENDING written afterwards would overwrite its result. */
            if (IoStatusBlock && !((uintptr_t)myos_iosb_async_ptr(IoStatusBlock) & 1))
                ((AFD_IO_STATUS_BLOCK *)IoStatusBlock)->Status = STATUS_PENDING;
            if (myos_thread_create(afd_accept_into_thread, c, 64 * 1024) < 0) {
                afd_async_unregister(&c->hdr);
                myos_free(c);
                status = STATUS_NO_MEMORY;
                break;
            }
            return STATUS_PENDING;
        }
        case AFD_WINE_CONNECT: {
            const struct afd_connect_params *cp = (const struct afd_connect_params *)in;
            if (!in || in_len < sizeof(*cp) || in_len < sizeof(*cp) + (ULONG)cp->addr_len) { status = STATUS_INVALID_PARAMETER; break; }
            status = afd_do_connect(s, (const uint8_t *)in + sizeof(*cp), cp->addr_len, !cp->synchronous);
            /* ConnectEx (synchronous = FALSE, overlapped) is not connect(): Windows completes it through the
             * OVERLAPPED / completion port and never fails it with WSAEWOULDBLOCK - libuv took that as an error. */
            if (!cp->synchronous && status == STATUS_DEVICE_NOT_READY) {
                status = afd_connect_go_async(s, (const char *)in + sizeof(*cp) + cp->addr_len,
                                              in_len - (ULONG)sizeof(*cp) - (ULONG)cp->addr_len,
                                              Event, ApcRoutine, ApcContext, IoStatusBlock);
                if (status == STATUS_PENDING) return STATUS_PENDING;
            }
            break;
        }
        case AFD_WINE_SHUTDOWN: {
            int how = (in && in_len >= sizeof(int)) ? *(const int *)in : 2;
            if (how == 0 || how == 2) s->shutdown_recv = 1;
            if (how == 1 || how == 2) s->shutdown_send = 1;
            /* a real half-close: SD_SEND sends our FIN (once the data sent so far is acked) and
             * the receive side stays open.  It used to be only these flags - the peer never saw
             * an EOF, and Node's socket.end() then waited for the peer's FIN while the peer
             * waited for ours. */
            if ((how == 1 || how == 2) && s->fd >= 0 && s->connected && s->type == WS_SOCK_STREAM)
                myos_net_shutdown(s->fd, how);
            status = STATUS_SUCCESS;
            break;
        }
        case AFD_WINE_RECVMSG: {
            const struct afd_recvmsg_params *rp = (const struct afd_recvmsg_params *)in;
            unsigned int ws_flags;
            int *addr_len_ptr;
            if (!in || in_len < sizeof(*rp)) { status = STATUS_INVALID_PARAMETER; break; }
            /* ws_flags carry Winsock MSG_* values (OOB=1, PEEK=2, WAITALL=8);
             * translate to the AFD_MSG_* encoding used by afd_do_recv(). */
            {
                unsigned int ws = rp->ws_flags_ptr ? *(unsigned int *)(uintptr_t)rp->ws_flags_ptr : 0;
                ws_flags = 0;
                if (ws & 0x1) ws_flags |= AFD_MSG_OOB;
                if (ws & 0x2) ws_flags |= AFD_MSG_PEEK;
                if (ws & 0x8) ws_flags |= AFD_MSG_WAITALL;
            }
            addr_len_ptr = (int *)(uintptr_t)rp->addr_len_ptr;
            {
                WSABUF_AFD sb[8], *bufs = afd_bufs_in((void *)(uintptr_t)rp->buffers_ptr, rp->count, sb, 8);
                afd_async_rw_t *ac = NULL;
                if (!bufs && rp->buffers_ptr) { status = STATUS_NO_MEMORY; break; }
                /* overlapped (force_async): never block, pend instead of WSAEWOULDBLOCK */
                status = afd_do_recv(s, bufs, rp->count, ws_flags | (rp->force_async ? AFD_MSG_NOWAIT : 0),
                                     (void *)(uintptr_t)rp->addr_ptr, addr_len_ptr, &info);
                if (status == STATUS_DEVICE_NOT_READY && rp->force_async)
                    status = afd_rw_go_async(s, 0, bufs, rp->count, 0, Event, ApcRoutine, ApcContext, IoStatusBlock, &ac);
                afd_bufs_done(bufs, (void *)(uintptr_t)rp->buffers_ptr, sb);
                if (ac) {
                    ac->ws_flags = ws_flags;
                    ac->addr = (void *)(uintptr_t)rp->addr_ptr;
                    ac->addr_len = addr_len_ptr;
                    ac->control = rp->control_ptr ? (WSABUF_AFD *)(uintptr_t)rp->control_ptr : NULL;
                    status = afd_rw_start(ac, IoStatusBlock);
                    if (status == STATUS_PENDING) return STATUS_PENDING;
                    break;
                }
            }
            if (status == STATUS_SUCCESS && rp->ws_flags_ptr) *(unsigned int *)(uintptr_t)rp->ws_flags_ptr = 0;
            /* WSARecvMsg control buffer: MyOS delivers no control messages (IP_PKTINFO, ECN,
             * UDP_COALESCED_INFO), so its length must become 0 like Wine's convert_control_headers
             * does.  Left at the caller's capacity, Firefox's QUIC (quinn-udp) parsed its
             * uninitialised buffer as cmsgs, met one with cmsg_len 0 and looped forever on the
             * socket thread (HTTP/3: page load never finished, xul.dll+0x712da06 at 100 % CPU). */
            if (status == STATUS_SUCCESS && rp->control_ptr) ((WSABUF_AFD *)(uintptr_t)rp->control_ptr)->len = 0;
            s->read_armed = 1;
            afd_poller_kick();
            break;
        }
        case AFD_WINE_SENDMSG: {
            const struct afd_sendmsg_params *sp = (const struct afd_sendmsg_params *)in;
            if (!in || in_len < sizeof(*sp)) { status = STATUS_INVALID_PARAMETER; break; }
            {
                WSABUF_AFD sb[8], *bufs = afd_bufs_in((void *)(uintptr_t)sp->buffers_ptr, sp->count, sb, 8);
                afd_async_rw_t *ac = NULL;
                if (!bufs && sp->buffers_ptr) { status = STATUS_NO_MEMORY; break; }
                status = afd_do_send(s, bufs, sp->count,
                                     (const void *)(uintptr_t)sp->addr_ptr, sp->addr_len, &info);
                /* a send that would block re-enables FD_WRITE (Windows' "re-enabling function"):
                 * the next time the socket is writable is reported */
                if (status == STATUS_DEVICE_NOT_READY) { s->write_armed = 1; afd_poller_kick(); }
                /* overlapped (force_async) on a non-blocking socket: what did not go out at once
                 * is sent by a helper thread - an overlapped stream send completes only when all
                 * of its data is sent (libuv's uv_write never sees a short WSASend) */
                if (sp->force_async && s->nonblock) {
                    ULONG_PTR total = 0;
                    for (unsigned int i = 0; i < sp->count; i++) total += bufs[i].len;
                    if (status == STATUS_DEVICE_NOT_READY ||
                        (status == STATUS_SUCCESS && s->type == WS_SOCK_STREAM && info < total)) {
                        if (status == STATUS_DEVICE_NOT_READY) info = 0;
                        status = afd_rw_go_async(s, 1, bufs, sp->count, info, Event, ApcRoutine, ApcContext,
                                                 IoStatusBlock, &ac);
                    }
                }
                afd_bufs_done(bufs, (void *)(uintptr_t)sp->buffers_ptr, sb);
                if (ac) {
                    if (sp->addr_ptr && sp->addr_len && sp->addr_len <= sizeof(ac->dst_buf)) {
                        memcpy(ac->dst_buf, (const void *)(uintptr_t)sp->addr_ptr, sp->addr_len);
                        ac->dst = ac->dst_buf; ac->dst_len = sp->addr_len;
                    }
                    status = afd_rw_start(ac, IoStatusBlock);
                    if (status == STATUS_PENDING) return STATUS_PENDING;
                    break;
                }
            }
            break;
        }
        case AFD_WINE_TRANSMIT: {
            const struct afd_transmit_params *tp = (const struct afd_transmit_params *)in;
            if (!in || in_len < sizeof(*tp)) { status = STATUS_INVALID_PARAMETER; break; }
            status = afd_do_transmit(s, tp, &info);
            break;
        }
        case AFD_WINE_ADDRESS_LIST_CHANGE:
            /* "tell me when this computer gets other addresses" (SIO_ADDRESS_LIST_CHANGE).  .NET asks on a socket that does not wait - Windows says
             * "would block" and signals the event of WSAEventSelect later.  "Not supported" ended Intel's graphics program before its window was
             * there (30.12.2026, every .NET program that listens to NetworkChange). */
            if (!in || in_len < sizeof(int)) { status = STATUS_BUFFER_TOO_SMALL; break; }
            s->addr_wait = 1;
            if (s->nonblock && !*(const int *)in) { ntdll_nsi_address_change(FileHandle, NULL, NULL); status = STATUS_DEVICE_NOT_READY; break; }
            return ntdll_nsi_address_change(FileHandle, Event, IoStatusBlock);
        case AFD_WINE_FIONBIO: {
            int v = 0;
            if (in && in_len >= sizeof(int)) v = *(const int *)in;
            else if (in && in_len >= 1) v = *(const uint8_t *)in;
            if (s->sel_event && !v) { status = STATUS_INVALID_PARAMETER; break; } /* WSAEINVAL while event-selected */
            s->nonblock = v ? 1 : 0;
            if (s->fd >= 0) myos_net_setopt(s->fd, MYOS_SOCKOPT_NONBLOCK, s->nonblock);
            status = STATUS_SUCCESS;
            break;
        }
        case AFD_WINE_COMPLETE_ASYNC: {
            NTSTATUS st = (in && in_len >= sizeof(NTSTATUS)) ? *(const NTSTATUS *)in : STATUS_SUCCESS;
            status = st;
            break;
        }
        case AFD_WINE_FIONREAD: {
            int avail = 0;
            if (s->fd >= 0) {
                int f = afd_current_flags(s, NULL);
                if (s->peek_len) avail = (int)s->peek_len;
                else if (f & AFD_POLL_READ) avail = 1;   /* kernel exposes no byte count */
            }
            status = afd_get_int(out, out_len, avail, &info);
            break;
        }
        case AFD_WINE_SIOCATMARK:
            status = afd_get_int(out, out_len, 1, &info);
            break;
        case AFD_WINE_GET_INTERFACE_LIST: {
            /* INTERFACE_INFO: ULONG iiFlags; sockaddr_gen(28) iiAddress, iiBroadcastAddress, iiNetmask */
            myos_net_config_t cfg;
            uint8_t *p = (uint8_t *)out;
            unsigned int n = 0;
            const unsigned int entry = 4 + 3 * 28;
            memset(&cfg, 0, sizeof(cfg));
            myos_net_getconfig(&cfg);
            if (!out || out_len < entry) { status = STATUS_BUFFER_TOO_SMALL; break; }
            memset(out, 0, out_len);
            #define AFD_PUT_IF(flags_, ip_, bcast_, mask_) do { \
                struct ws_sockaddr_in *a_; \
                *(ULONG *)(p + n * entry) = (flags_); \
                a_ = (struct ws_sockaddr_in *)(p + n * entry + 4);        a_->family = WS_AF_INET; a_->addr = (ip_); \
                a_ = (struct ws_sockaddr_in *)(p + n * entry + 4 + 28);   a_->family = WS_AF_INET; a_->addr = (bcast_); \
                a_ = (struct ws_sockaddr_in *)(p + n * entry + 4 + 56);   a_->family = WS_AF_INET; a_->addr = (mask_); \
                n++; } while (0)
            AFD_PUT_IF(0x1 | 0x4, 0x0100007fu, 0x0100007fu, 0x000000ffu);   /* lo: IFF_UP|IFF_LOOPBACK */
            if (cfg.ip && out_len >= 2 * entry)
                AFD_PUT_IF(0x1 | 0x2 | 0x10, cfg.ip, (cfg.ip & cfg.netmask) | ~cfg.netmask, cfg.netmask);
            #undef AFD_PUT_IF
            info = n * entry;
            status = STATUS_SUCCESS;
            break;
        }
        case AFD_WINE_KEEPALIVE_VALS:
            status = STATUS_SUCCESS;
            break;
        case AFD_WINE_MESSAGE_SELECT: {
            const struct afd_message_select_params *mp = (const struct afd_message_select_params *)in;
            if (!in || in_len < sizeof(*mp)) { status = STATUS_INVALID_PARAMETER; break; }
            s->msg_window = mp->window;
            s->msg_message = mp->message;
            s->msg_mask = mp->mask;
            s->sel_event = NULL;
            if (mp->window && mp->mask) {
                s->nonblock = 1;
                if (s->fd >= 0) myos_net_setopt(s->fd, MYOS_SOCKOPT_NONBLOCK, 1);
                /* like WSAEventSelect: every event re-armed, the poller posts what already holds */
                s->read_armed = s->accept_armed = s->write_armed = 1;
                s->close_reported = 0;
                afd_ensure_poller(); afd_poller_kick();
            }
            status = STATUS_SUCCESS;
            break;
        }
        case AFD_WINE_GETPEERNAME: {
            myos_sockaddr_t peer;
            int n;
            if (s->fd < 0) { status = STATUS_INVALID_HANDLE; break; }
            memset(&peer, 0, sizeof(peer));
            afd_connect_check(s);
            if (myos_net_getpeername(s->fd, &peer) < 0 || !s->connected) { status = STATUS_INVALID_CONNECTION; break; }
            n = ws_sockaddr_from_myos(&peer, s->family, out, (int)out_len);
            if (n < 0) { status = STATUS_BUFFER_TOO_SMALL; break; }
            info = (ULONG_PTR)n;
            status = STATUS_SUCCESS;
            break;
        }
        case AFD_WINE_DEFER:
            status = STATUS_SUCCESS;
            break;
        case AFD_WINE_GET_INFO: {
            struct afd_get_info_params *gp = (struct afd_get_info_params *)out;
            if (!out || out_len < sizeof(*gp)) { status = STATUS_BUFFER_TOO_SMALL; break; }
            gp->family = s->family; gp->type = s->type; gp->protocol = s->protocol;
            info = sizeof(*gp);
            status = STATUS_SUCCESS;
            break;
        }
        case AFD_WINE_GET_SO_ACCEPTCONN: status = afd_get_int(out, out_len, s->listening, &info); break;
        case AFD_WINE_GET_SO_BROADCAST:  status = afd_get_int(out, out_len, s->broadcast, &info); break;
        case AFD_WINE_SET_SO_BROADCAST:  status = afd_set_int(in, in_len, &s->broadcast); break;
        case AFD_WINE_GET_SO_ERROR: {
            int err = (s->fd >= 0) ? myos_net_getopt(s->fd, MYOS_SOCKOPT_ERROR) : 0;
            if (s->fd >= 0) afd_connect_check(s);
            if (s->connect_err) err = s->connect_err == STATUS_IO_TIMEOUT ? 10060 : 10061;   /* WSAETIMEDOUT, WSAECONNREFUSED */
            status = afd_get_int(out, out_len, err > 0 ? err : 0, &info);
            break;
        }
        case AFD_WINE_GET_SO_KEEPALIVE:  status = afd_get_int(out, out_len, s->keepalive, &info); break;
        case AFD_WINE_SET_SO_KEEPALIVE:
            status = afd_set_int(in, in_len, &s->keepalive);
            if (status == STATUS_SUCCESS && s->fd >= 0) myos_net_setopt(s->fd, MYOS_SOCKOPT_KEEPALIVE, s->keepalive);
            break;
        case AFD_WINE_GET_SO_LINGER: {
            uint16_t *l = (uint16_t *)out;
            if (!out || out_len < 4) { status = STATUS_BUFFER_TOO_SMALL; break; }
            l[0] = (uint16_t)s->linger_on; l[1] = (uint16_t)s->linger_sec;
            info = 4; status = STATUS_SUCCESS;
            break;
        }
        case AFD_WINE_SET_SO_LINGER: {
            const uint16_t *l = (const uint16_t *)in;
            if (!in || in_len < 4) { status = STATUS_BUFFER_TOO_SMALL; break; }
            s->linger_on = l[0]; s->linger_sec = l[1];
            if (s->fd >= 0) myos_net_setopt(s->fd, MYOS_SOCKOPT_ABORT, s->linger_on && !s->linger_sec);
            status = STATUS_SUCCESS;
            break;
        }
        case AFD_WINE_GET_SO_OOBINLINE:  status = afd_get_int(out, out_len, s->oobinline, &info); break;
        case AFD_WINE_SET_SO_OOBINLINE:  status = afd_set_int(in, in_len, &s->oobinline); break;
        case AFD_WINE_SET_SO_RCVBUF:     status = afd_set_int(in, in_len, &s->rcvbuf); break;
        case AFD_WINE_GET_SO_RCVBUF:     status = afd_get_int(out, out_len, s->rcvbuf, &info); break;
        case AFD_WINE_SET_SO_RCVTIMEO:
            status = afd_set_int(in, in_len, &s->rcvtimeo_ms);
            if (status == STATUS_SUCCESS && s->fd >= 0) myos_net_setopt(s->fd, MYOS_SOCKOPT_RCVTIMEO, s->rcvtimeo_ms);
            break;
        case AFD_WINE_GET_SO_RCVTIMEO:   status = afd_get_int(out, out_len, s->rcvtimeo_ms, &info); break;
        case AFD_WINE_GET_SO_REUSEADDR:  status = afd_get_int(out, out_len, s->reuseaddr, &info); break;
        case AFD_WINE_SET_SO_REUSEADDR:
            status = afd_set_int(in, in_len, &val);
            if (status == STATUS_SUCCESS && val && s->exclusive) status = STATUS_INVALID_PARAMETER;       /* a socket is one or the other */
            if (status == STATUS_SUCCESS) s->reuseaddr = val != 0;
            if (status == STATUS_SUCCESS && s->fd >= 0) myos_net_setopt(s->fd, MYOS_SOCKOPT_REUSEADDR, s->reuseaddr ? 1 : s->exclusive ? 2 : 0);
            break;
        case AFD_WINE_SET_SO_SNDBUF:     status = afd_set_int(in, in_len, &s->sndbuf); break;
        case AFD_WINE_GET_SO_SNDBUF:     status = afd_get_int(out, out_len, s->sndbuf, &info); break;
        case AFD_WINE_GET_SO_SNDTIMEO:   status = afd_get_int(out, out_len, s->sndtimeo_ms, &info); break;
        case AFD_WINE_SET_SO_SNDTIMEO:
            status = afd_set_int(in, in_len, &s->sndtimeo_ms);
            if (status == STATUS_SUCCESS && s->fd >= 0) myos_net_setopt(s->fd, MYOS_SOCKOPT_SNDTIMEO, s->sndtimeo_ms);
            break;
        case AFD_WINE_GET_IPV6_V6ONLY:   status = afd_get_int(out, out_len, s->v6only, &info); break;
        case AFD_WINE_SET_IPV6_V6ONLY:
            if (s->bound) { status = STATUS_INVALID_PARAMETER; break; }
            status = afd_set_int(in, in_len, &val);
            if (status == STATUS_SUCCESS && s->family == WS_AF_INET6) s->v6only = val != 0;
            if (status == STATUS_SUCCESS && s->fd >= 0) myos_net_setopt(s->fd, MYOS_SOCKOPT_V6ONLY, s->v6only != 0);
            break;
        case AFD_WINE_GET_TCP_NODELAY:   status = afd_get_int(out, out_len, s->nodelay, &info); break;
        case AFD_WINE_SET_TCP_NODELAY:
            status = afd_set_int(in, in_len, &s->nodelay);
            if (status == STATUS_SUCCESS && s->fd >= 0) myos_net_setopt(s->fd, MYOS_SOCKOPT_NODELAY, s->nodelay);
            break;
        case AFD_WINE_GET_SO_CONNECT_TIME: {
            int secs = -1;
            if (s->connected) secs = (int)((myos_timer_get_monotonic_us() - s->connect_time_us) / 1000000ULL);
            status = afd_get_int(out, out_len, secs, &info);
            break;
        }
        case AFD_WINE_GET_SO_EXCLUSIVEADDRUSE: status = afd_get_int(out, out_len, s->exclusive, &info); break;
        case AFD_WINE_SET_SO_EXCLUSIVEADDRUSE:
            status = afd_set_int(in, in_len, &val);
            if (status == STATUS_SUCCESS && val && s->reuseaddr) status = STATUS_INVALID_PARAMETER;
            if (status == STATUS_SUCCESS) s->exclusive = val != 0;
            if (status == STATUS_SUCCESS && s->fd >= 0) myos_net_setopt(s->fd, MYOS_SOCKOPT_REUSEADDR, s->exclusive ? 2 : s->reuseaddr ? 1 : 0);
            break;
        case AFD_WINE_GET_IP_OPTIONS:
            /* no IP options are ever set on our sockets: an empty option list, as Windows reports
             * it (length 0).  sshd-session's check_ip_options() takes any byte it gets back as
             * source-route options and ends the connection ("... with IP opts: 00 00 00 00"). */
            info = 0;
            status = STATUS_SUCCESS;
            break;
        case AFD_WINE_GET_IPX_PTYPE:
        case AFD_WINE_SET_IPX_PTYPE:
        case AFD_WINE_GET_IRLMP_ENUMDEVICES:
            status = STATUS_NOT_SUPPORTED;
            break;
        default: {
            const int n = (int)WINE_AFD_IOC_INDEX(code);
            unsigned int k = 0;
            while (k < AFD_KEPT_OPTS && n != afd_kept_opts[k].get && n != afd_kept_opts[k].get + 1) k++;
            if (k < AFD_KEPT_OPTS && n == afd_kept_opts[k].get) {
                status = afd_get_int(out, out_len, s->kept_set & (1u << k) ? s->kept[k] : s->type == WS_SOCK_STREAM ? afd_kept_opts[k].tcp : afd_kept_opts[k].udp, &info);
            } else if (k < AFD_KEPT_OPTS) {
                status = afd_set_int(in, in_len, &s->kept[k]);
                if (status == STATUS_SUCCESS) s->kept_set |= 1u << k;
            } else if (n >= AFD_WINE_SET_IP_ADD_MEMBERSHIP && n <= AFD_WINE_SET_IPV6_RECVTCLASS) {
                status = STATUS_SUCCESS;                      /* groups, sources: accepted */
            } else {
                status = STATUS_NOT_SUPPORTED;
            }
            break;
        }
        }
        break;
    }

    /* MYOS_AFD_TRACE=1: one line per socket IOCTL (Firefox networking). */
    {
        static int trace_state;
        if (!trace_state) {
            const char *v = myos_getenv("MYOS_AFD_TRACE");
            trace_state = (v && v[0] == '1') ? 1 : -1;
        }
        if (trace_state == 1 && code != IOCTL_AFD_POLL) {
            char buf[160];
            _snprintf(buf, sizeof(buf) - 1, "[AFDT] pid=%d tid=%d fd=%d code=0x%x in=%u out=%u -> status=0x%x info=%lu\n",
                      myos_get_pid(), myos_thread_self(), s->fd, (unsigned)code, (unsigned)in_len, (unsigned)out_len,
                      (unsigned)status, (unsigned long)info);
            myos_print(buf);
        }
    }
    /* Synchronous failure: like wineserver (async_set_result) signal nothing -
     * no event, no APC, no completion packet (see npipe_complete_io). */
    if (((ULONG)status & 0xc0000000) == 0xc0000000) {   /* error severity only */
        AFD_IO_STATUS_BLOCK *iosb = (AFD_IO_STATUS_BLOCK *)IoStatusBlock;
        if (iosb) { iosb->Status = status; iosb->Information = info; }
        return status;
    }
    afd_complete(Event, ApcRoutine, ApcContext, IoStatusBlock, status, info, 0);
    if (s->completion_port && ApcContext &&
        !((s->io_completion_flags & AFD_FILE_SKIP_COMPLETION_PORT_ON_SUCCESS) && NT_SUCCESS(status)))
        NtSetIoCompletion(s->completion_port, s->completion_key, (ULONG_PTR)ApcContext, status, (ULONG)info);
    return status;
}

/* ======================================================================
 * ws2_32 unix-side name resolution (__wine_unix_call for ws2_32.dll)
 * ====================================================================== */

struct getaddrinfo_params { const char *node; const char *service; const struct ws_addrinfo *hints; struct ws_addrinfo *info; unsigned int *size; };
struct gethostbyaddr_params { const void *addr; int len; int family; struct ws_hostent *host; unsigned int *size; };
struct gethostbyname_params { const char *name; struct ws_hostent *host; unsigned int *size; };
struct gethostname_params { char *name; unsigned int size; };
struct getnameinfo_params { const void *addr; int addr_len; char *host; DWORD host_len; char *serv; DWORD serv_len; int flags; };

static int afd_isdigit(char c) { return c >= '0' && c <= '9'; }

static int afd_parse_ipv4(const char *s, uint32_t *out)
{
    uint32_t parts[4];
    int i = 0, pos = 0;
    if (!s || !*s) return 0;
    for (i = 0; i < 4; i++) {
        uint32_t v = 0; int digits = 0;
        while (afd_isdigit(s[pos])) { v = v * 10 + (uint32_t)(s[pos] - '0'); if (v > 255) return 0; pos++; digits++; }
        if (!digits) return 0;
        parts[i] = v;
        if (i < 3) { if (s[pos] != '.') return 0; pos++; }
    }
    if (s[pos]) return 0;
    *out = parts[0] | (parts[1] << 8) | (parts[2] << 16) | (parts[3] << 24);
    return 1;
}

static int afd_hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int afd_parse_ipv6(const char *s, uint8_t out[16])
{
    uint16_t words[8];
    int nwords = 0, dbl = -1;
    const char *p = s;
    if (!s || !*s) return 0;
    if (p[0] == ':' ) { if (p[1] != ':') return 0; dbl = 0; p += 2; }
    while (*p) {
        int v = 0, digits = 0;
        while (afd_hexval(*p) >= 0 && digits < 4) { v = v * 16 + afd_hexval(*p); p++; digits++; }
        if (!digits) return 0;
        if (nwords >= 8) return 0;
        words[nwords++] = (uint16_t)v;
        if (*p == ':') {
            p++;
            if (*p == ':') { if (dbl >= 0) return 0; dbl = nwords; p++; }
            else if (!*p) return 0;
        } else if (*p) return 0;
    }
    if (dbl < 0 && nwords != 8) return 0;
    if (dbl >= 0 && nwords >= 8) return 0;
    memset(out, 0, 16);
    {
        int tail = nwords - (dbl >= 0 ? dbl : nwords);
        int head = dbl >= 0 ? dbl : nwords;
        for (int i = 0; i < head; i++) { out[i * 2] = (uint8_t)(words[i] >> 8); out[i * 2 + 1] = (uint8_t)words[i]; }
        for (int i = 0; i < tail; i++) {
            int wi = 8 - tail + i;
            out[wi * 2] = (uint8_t)(words[head + i] >> 8); out[wi * 2 + 1] = (uint8_t)words[head + i];
        }
    }
    return 1;
}

static int afd_strcasecmp(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + 32) : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + 32) : *b;
        if (ca != cb) return 1;
        a++; b++;
    }
    return *a || *b;
}

static int afd_service_port(const char *service, int *port)
{
    static const struct { const char *name; int port; } known[] = {
        { "http", 80 }, { "https", 443 }, { "ftp", 21 }, { "ssh", 22 }, { "telnet", 23 },
        { "smtp", 25 }, { "domain", 53 }, { "pop3", 110 }, { "imap", 143 }, { "ntp", 123 },
        { "irc", 6667 }, { "ldap", 389 }, { "www", 80 }, { "echo", 7 }, { "daytime", 13 },
    };
    if (!service || !*service) { *port = 0; return 1; }
    if (afd_isdigit(service[0])) {
        int v = 0;
        for (const char *p = service; *p; p++) { if (!afd_isdigit(*p)) return 0; v = v * 10 + (*p - '0'); if (v > 65535) return 0; }
        *port = v;
        return 1;
    }
    for (unsigned int i = 0; i < sizeof(known) / sizeof(known[0]); i++)
        if (!afd_strcasecmp(known[i].name, service)) { *port = known[i].port; return 1; }
    return 0;
}

static const char *afd_hostname(void)
{
    const char *n = myos_getenv("COMPUTERNAME");
    if (!n || !*n) n = myos_getenv("HOSTNAME");
    return (n && *n) ? n : "myos";
}

/* Every address of a name (2026-12-23): a program that gets one address only is stuck when that machine does not
 * answer; on Windows it gets the list and tries the next one. */
#define AFD_MAX_ADDRS 16
typedef struct { int n4, n6, six_first; uint32_t v4[AFD_MAX_ADDRS]; uint8_t v6[AFD_MAX_ADDRS][16]; } afd_addrs_t;

static int afd_resolve_name_inner(const char *node, int want_family, afd_addrs_t *r)
{
    myos_sockaddr_t sa[AFD_MAX_ADDRS];
    int n;

    memset(r, 0, sizeof(*r));
    if (!node || !*node) return 0;
    if (afd_parse_ipv4(node, &r->v4[0])) return r->n4 = 1;
    if (afd_parse_ipv6(node, r->v6[0])) return r->n6 = 1;
    if (!afd_strcasecmp(node, "localhost")) {                  /* ::1 first, as on Windows */
        if (want_family != WS_AF_INET6) { r->v4[0] = 0x0100007fu; r->n4 = 1; }
        if (want_family != WS_AF_INET) { r->v6[0][15] = 1; r->n6 = 1; }
        r->six_first = 1;
        return 1;
    }
    if (!afd_strcasecmp(node, afd_hostname())) {               /* this computer's name: its addresses on the network (programs show them, others call them) */
        myos_net_config_t i4;
        myos_net_config6_t i6;
        memset(&i4, 0, sizeof(i4)); memset(&i6, 0, sizeof(i6));
        if (want_family != WS_AF_INET6) {
            myos_net_getconfig(&i4);
            r->v4[r->n4++] = i4.ip && (i4.flags & MYOS_NET_CONFIGURED) ? i4.ip : 0x0100007fu;
        }
        if (want_family != WS_AF_INET) {
            myos_net_getconfig6(&i6);
            if (i6.ip6[0]) memcpy(r->v6[r->n6++], i6.ip6, 16);
            else if (want_family == WS_AF_INET6) r->v6[r->n6++][15] = 1;
        }
        r->six_first = 1;
        return 1;
    }
    n = myos_dns_resolve_all(node, want_family == WS_AF_INET ? 1 : want_family == WS_AF_INET6 ? 2 : 3, sa, AFD_MAX_ADDRS);
    if (n <= 0 && want_family != WS_AF_INET6) {          /* a kernel without that call */
        uint32_t ip = myos_dns_resolve(node);
        if (ip) { r->v4[0] = ip; r->n4 = 1; }
    }
    for (int i = 0; i < n; i++) {
        if (sa[i].family == MYOS_AF_INET6) memcpy(r->v6[r->n6++], sa[i].v6, 16);
        else r->v4[r->n4++] = sa[i].v4;
    }
    return r->n4 || r->n6;
}

static int afd_resolve_name(const char *node, int want_family, afd_addrs_t *a)
{
    static unsigned int logged;
    int r = afd_resolve_name_inner(node, want_family, a);
    if (logged < 40) {
        char buf[200];
        uint32_t ip = a->v4[0];
        logged++;
        _snprintf(buf, sizeof(buf) - 1, "[AFD] resolve '%s' family=%d -> %s v4=%u.%u.%u.%u (%d) v6=%d\n",
                  node ? node : "(null)", want_family, r ? "ok" : "FAILED",
                  ip & 0xFF, (ip >> 8) & 0xFF, (ip >> 16) & 0xFF, (ip >> 24) & 0xFF, a->n4, a->n6);
        buf[sizeof(buf) - 1] = 0;
        myos_print(buf);
    }
    return r;
}

static NTSTATUS afd_unix_getaddrinfo(void *args)
{
    struct getaddrinfo_params *params = (struct getaddrinfo_params *)args;
    const struct ws_addrinfo *hints = params->hints;
    int family = hints ? hints->ai_family : WS_AF_UNSPEC;
    int flags = hints ? hints->ai_flags : 0;
    int socktype = hints ? hints->ai_socktype : 0;
    int protocol = hints ? hints->ai_protocol : 0;
    int port = 0;
    afd_addrs_t r;
    unsigned int needed = 0, count = 0;
    struct ws_addrinfo *dst, *prev = NULL;
    uint8_t *next;
    const char *canon = NULL;

    if (!afd_service_port(params->service, &port)) return WSANO_DATA;   /* EAI_SERVICE */
    if (family != WS_AF_UNSPEC && family != WS_AF_INET && family != WS_AF_INET6) return WSAEAFNOSUPPORT;

    if (!params->node) {
        memset(&r, 0, sizeof(r));
        if (family != WS_AF_INET6) { r.v4[0] = (flags & WS_AI_PASSIVE) ? 0 : 0x0100007fu; r.n4 = 1; }
        if (family != WS_AF_INET) { if (!(flags & WS_AI_PASSIVE)) r.v6[0][15] = 1; r.n6 = 1; }
        r.six_first = 1;
    } else if (!afd_resolve_name(params->node, family, &r)) {
        return WSAHOST_NOT_FOUND;
    }
    if (family == WS_AF_INET) r.n6 = 0;
    if (family == WS_AF_INET6) r.n4 = 0;
    if (!r.n4 && !r.n6) return WSAHOST_NOT_FOUND;

    if ((flags & WS_AI_CANONNAME) && params->node) canon = params->node;

    count = (unsigned int)(r.n4 + r.n6);
    needed = count * (unsigned int)sizeof(struct ws_addrinfo);
    needed += (unsigned int)r.n4 * sizeof(struct ws_sockaddr_in) + (unsigned int)r.n6 * sizeof(struct ws_sockaddr_in6);
    if (canon) needed += (unsigned int)strlen(canon) + 1;
    if (*params->size < needed) { *params->size = needed; return ERROR_INSUFFICIENT_BUFFER; }

    memset(params->info, 0, needed);
    dst = params->info;
    next = (uint8_t *)(dst + count);
    for (int i = 0; i < (int)count; i++) {
        const int pass = r.six_first ? i < r.n6 : i >= r.n4;            /* names of other computers: the IPv4 addresses first */
        const int k = !pass ? (r.six_first ? i - r.n6 : i) : (r.six_first ? i : i - r.n4);
        dst->ai_flags = flags & ~(WS_AI_CANONNAME);
        dst->ai_family = pass == 0 ? WS_AF_INET : WS_AF_INET6;
        dst->ai_socktype = socktype;
        dst->ai_protocol = protocol ? protocol : (socktype == WS_SOCK_STREAM ? WS_IPPROTO_TCP : socktype == WS_SOCK_DGRAM ? WS_IPPROTO_UDP : 0);
        if (canon && !prev) {
            dst->ai_canonname = (char *)next;
            strcpy(dst->ai_canonname, canon);
            next += strlen(canon) + 1;
        }
        if (pass == 0) {
            struct ws_sockaddr_in *a = (struct ws_sockaddr_in *)next;
            a->family = WS_AF_INET; a->port = ws_ntohs((uint16_t)port); a->addr = r.v4[k];
            dst->ai_addrlen = sizeof(*a);
        } else {
            struct ws_sockaddr_in6 *a = (struct ws_sockaddr_in6 *)next;
            a->family = WS_AF_INET6; a->port = ws_ntohs((uint16_t)port); memcpy(a->addr, r.v6[k], 16);
            dst->ai_addrlen = sizeof(*a);
        }
        dst->ai_addr = next;
        next += dst->ai_addrlen;
        dst->ai_next = NULL;
        if (prev) prev->ai_next = dst;
        prev = dst;
        dst++;
    }
    return 0;
}

static NTSTATUS afd_fill_hostent(struct ws_hostent *host, unsigned int *size, const char *name,
                                 int family, const void *addr, int addr_len, int count)
{
    unsigned int needed = sizeof(struct ws_hostent) + (unsigned int)strlen(name) + 1
                        + sizeof(char *)            /* aliases terminator */
                        + (unsigned int)(count + 1) * sizeof(char *)        /* addr list + terminator */
                        + (unsigned int)(addr_len * count);
    char *p;
    if (*size < needed) { *size = needed; return ERROR_INSUFFICIENT_BUFFER; }
    memset(host, 0, needed);
    host->h_addrtype = (short)family;
    host->h_length = (short)addr_len;
    p = (char *)(host + 1);
    host->h_aliases = (char **)p;   p += sizeof(char *);
    host->h_addr_list = (char **)p; p += (unsigned int)(count + 1) * sizeof(char *);
    for (int i = 0; i < count; i++) {
        host->h_addr_list[i] = p;
        memcpy(p, (const char *)addr + i * addr_len, (size_t)addr_len); p += addr_len;
    }
    host->h_name = p;
    strcpy(p, name);
    return 0;
}

static NTSTATUS afd_unix_gethostbyname(void *args)
{
    struct gethostbyname_params *params = (struct gethostbyname_params *)args;
    afd_addrs_t r;
    const char *name = params->name ? params->name : "";

    if (!afd_resolve_name(name, WS_AF_INET, &r) || !r.n4) return WSAHOST_NOT_FOUND;
    return afd_fill_hostent(params->host, params->size, name, WS_AF_INET, r.v4, 4, r.n4);
}

static void afd_format_ipv4(uint32_t ip, char *out, unsigned int out_len)
{
    char tmp[16];
    int pos = 0;
    for (int i = 0; i < 4; i++) {
        unsigned int b = (ip >> (8 * i)) & 0xff;
        char d[4]; int n = 0;
        if (b >= 100) d[n++] = (char)('0' + b / 100);
        if (b >= 10) d[n++] = (char)('0' + (b / 10) % 10);
        d[n++] = (char)('0' + b % 10);
        for (int k = 0; k < n; k++) tmp[pos++] = d[k];
        if (i < 3) tmp[pos++] = '.';
    }
    tmp[pos] = 0;
    if (out_len) { strncpy(out, tmp, out_len - 1); out[out_len - 1] = 0; }
}

/* RFC 5952: small letters, no leading zeros, "::" for the longest run of zeros; programs compare such texts ("::1") */
static void afd_format_ipv6(const uint8_t a[16], char *out, unsigned int out_len)
{
    static const char hex[] = "0123456789abcdef";
    char tmp[64]; int pos = 0, best = -1, best_n = 1, mapped = 1;
    unsigned int w[8];
    for (int i = 0; i < 8; i++) w[i] = ((unsigned int)a[i * 2] << 8) | a[i * 2 + 1];
    for (int i = 0; i < 5; i++) if (w[i]) mapped = 0;
    if (w[5] != 0xffff) mapped = 0;
    for (int i = 0; i < 8; i++) {
        int n = 0;
        while (i + n < 8 && !w[i + n]) n++;
        if (n > best_n) { best = i; best_n = n; }
        i += n;
    }
    for (int i = 0; i < (mapped ? 6 : 8); i++) {
        int started = 0;
        if (i == best) { tmp[pos++] = ':'; if (!i) tmp[pos++] = ':'; i += best_n - 1; continue; }
        for (int sh = 12; sh >= 0; sh -= 4) {
            unsigned int nib = (w[i] >> sh) & 0xf;
            if (nib || started || sh == 0) { tmp[pos++] = hex[nib]; started = 1; }
        }
        if (i < 7) tmp[pos++] = ':';
    }
    if (mapped) { uint32_t v4; memcpy(&v4, a + 12, 4); afd_format_ipv4(v4, tmp + pos, 20); }
    else tmp[pos] = 0;
    if (out_len) { strncpy(out, tmp, out_len - 1); out[out_len - 1] = 0; }
}

static NTSTATUS afd_unix_gethostbyaddr(void *args)
{
    struct gethostbyaddr_params *params = (struct gethostbyaddr_params *)args;
    char name[64];
    if (params->family == WS_AF_INET && params->len >= 4) {
        uint32_t ip; memcpy(&ip, params->addr, 4);
        if (ip == 0x0100007fu) strcpy(name, "localhost"); else afd_format_ipv4(ip, name, sizeof(name));
        return afd_fill_hostent(params->host, params->size, name, WS_AF_INET, params->addr, 4, 1);
    }
    if (params->family == WS_AF_INET6 && params->len >= 16) {
        afd_format_ipv6((const uint8_t *)params->addr, name, sizeof(name));
        return afd_fill_hostent(params->host, params->size, name, WS_AF_INET6, params->addr, 16, 1);
    }
    return WSAEAFNOSUPPORT;
}

static NTSTATUS afd_unix_gethostname(void *args)
{
    struct gethostname_params *params = (struct gethostname_params *)args;
    const char *n = afd_hostname();
    if (!params->name || params->size == 0) return WSAEFAULT;
    if (strlen(n) + 1 > params->size) return WSAEFAULT;
    strcpy(params->name, n);
    return 0;
}

static NTSTATUS afd_unix_getnameinfo(void *args)
{
    struct getnameinfo_params *params = (struct getnameinfo_params *)args;
    const struct ws_sockaddr_in *in = (const struct ws_sockaddr_in *)params->addr;
    uint16_t port;
    if (!in || params->addr_len < 4) return WSAEFAULT;
    if (in->family == WS_AF_INET && params->addr_len >= (int)sizeof(*in)) {
        if (params->host && params->host_len) {
            if (in->addr == 0x0100007fu && !(params->flags & WS_NI_NUMERICHOST))
                { strncpy(params->host, "localhost", params->host_len - 1); params->host[params->host_len - 1] = 0; }
            else afd_format_ipv4(in->addr, params->host, params->host_len);
        }
        port = ws_ntohs(in->port);
    } else if (in->family == WS_AF_INET6 && params->addr_len >= (int)sizeof(struct ws_sockaddr_in6)) {
        const struct ws_sockaddr_in6 *in6 = (const struct ws_sockaddr_in6 *)params->addr;
        if (params->host && params->host_len) {
            char t[80];
            afd_format_ipv6(in6->addr, t, sizeof(t));
            if (in6->scope_id && in6->addr[0] == 0xfe && (in6->addr[1] & 0xc0) == 0x80) {                /* fe80::1%2 */
                char num[12]; int n = 0, l = (int)strlen(t); uint32_t v = in6->scope_id;
                do num[n++] = (char)('0' + v % 10); while (v /= 10);
                t[l++] = '%'; while (n) t[l++] = num[--n];
                t[l] = 0;
            }
            if (!(params->flags & WS_NI_NUMERICHOST) && !strcmp(t, "::1")) strcpy(t, "localhost");
            strncpy(params->host, t, params->host_len - 1); params->host[params->host_len - 1] = 0;
        }
        port = ws_ntohs(in6->port);
    } else return WSAEAFNOSUPPORT;
    if (params->serv && params->serv_len) {
        char tmp[8]; int n = 0; unsigned int v = port;
        char rev[8]; int r = 0;
        do { rev[r++] = (char)('0' + v % 10); v /= 10; } while (v && r < 7);
        while (r) tmp[n++] = rev[--r];
        tmp[n] = 0;
        strncpy(params->serv, tmp, params->serv_len - 1); params->serv[params->serv_len - 1] = 0;
    }
    return 0;
}

typedef NTSTATUS (*afd_unix_fn)(void *);
static const afd_unix_fn afd_unix_funcs[] = {
    afd_unix_getaddrinfo,
    afd_unix_gethostbyaddr,
    afd_unix_gethostbyname,
    afd_unix_gethostname,
    afd_unix_getnameinfo,
};

/* Identity used as the unixlib handle for ws2_32.dll. */
void *ntdll_afd_unix_handle(void)
{
    return (void *)afd_unix_funcs;
}

int ntdll_afd_module_is_ws2_32(void *module)
{
    return module && RtlFindExportedRoutineByName(module, "WSAStartup") &&
           RtlFindExportedRoutineByName(module, "WSASocketW");
}

NTSTATUS ntdll_afd_unix_call(unsigned int code, void *args)
{
    if (code >= sizeof(afd_unix_funcs) / sizeof(afd_unix_funcs[0])) return STATUS_NOT_IMPLEMENTED;
    return afd_unix_funcs[code](args);
}
