/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_wine_shim.c — Shims for Wine-internal symbols
 *
 * Provides implementations for Wine-internal functions and globals
 * that are referenced by Wine PE source files but not available
 * in our ntdll_myos backend. These are mostly:
 *  - Locale/codepage conversion functions (from Wine's locale.c)
 *  - CRT functions (sprintf, swprintf, wcsnicmp)
 *  - Crypto helpers (sha1, sha256, crc32)
 *  - Debug/diagnostic functions
 *  - Global variables (user_shared_data)
 */

#include <stdint.h>
#include "ntdll_myos_arch.h"
#include <stddef.h>
#include <setjmp.h>
#include "dll_debug.h"

typedef long NTSTATUS;
typedef unsigned long ULONG;
typedef unsigned long long ULONG_PTR;
typedef unsigned long DWORD;
typedef unsigned short USHORT;
typedef unsigned short WCHAR;
typedef int BOOL;
typedef unsigned char BYTE;
typedef unsigned int UINT;
typedef unsigned char BOOLEAN;
typedef void *HANDLE;
typedef void *HWND;
typedef ULONG_PTR WPARAM;
typedef long LONG_PTR;
typedef LONG_PTR LPARAM;
typedef long LONG;
typedef void *WNDPROC;

#define STATUS_SUCCESS          ((NTSTATUS)0)
#define STATUS_NOT_IMPLEMENTED  ((NTSTATUS)0xC0000002L)
#define STATUS_BUFFER_TOO_SMALL ((NTSTATUS)0xC0000023L)
#define STATUS_NO_MEMORY        ((NTSTATUS)0xC0000017L)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)
#define STATUS_UNSUCCESSFUL     ((NTSTATUS)0xC0000001L)
#define STATUS_NOT_SUPPORTED    ((NTSTATUS)0xC00000BBL)
#define STATUS_PORT_NOT_SET     ((NTSTATUS)0xC0000353L)
#define STATUS_DEBUGGER_INACTIVE ((NTSTATUS)0xC0000354L)
#define STATUS_NO_CALLBACK_ACTIVE ((NTSTATUS)0xC0000258L)
#define MYOS_NTUSER_INIT_BUILTIN_CLASSES 13
#define MYOS_CALLBACK_INLINE_DEPTH 4
#define TRUE 1
#define FALSE 0
#define WM_NOTIFY 0x004e
#define WM_CHAR 0x0102
#define LVN_FIRST ((UINT)-100)
#define LVN_ITEMCHANGED (LVN_FIRST - 1)
#define LVN_KEYDOWN (LVN_FIRST - 55)
#define TTN_FIRST ((UINT)-520)
#define TTN_GETDISPINFOA (TTN_FIRST - 0)
#define TBN_FIRST ((UINT)-700)
#define TBN_HOTITEMCHANGE (TBN_FIRST - 13)

#ifndef MYOS_WINE_CALLBACK_DEBUG
#define MYOS_WINE_CALLBACK_DEBUG 0
#endif

#if MYOS_WINE_CALLBACK_DEBUG
#define WINE_CB_DBG(...) DbgPrint(__VA_ARGS__)
#else
#define WINE_CB_DBG(...) do { } while (0)
#endif

enum wm_char_mapping
{
    WMCHAR_MAP_POSTMESSAGE,
    WMCHAR_MAP_SENDMESSAGE,
    WMCHAR_MAP_SENDMESSAGETIMEOUT,
    WMCHAR_MAP_RECVMESSAGE,
    WMCHAR_MAP_DISPATCHMESSAGE,
    WMCHAR_MAP_CALLWINDOWPROC,
    WMCHAR_MAP_ISDIALOGMESSAGE,
    WMCHAR_MAP_COUNT,
    WMCHAR_MAP_NOMAPPING = WMCHAR_MAP_COUNT
};

typedef struct _RECT
{
    int left;
    int top;
    int right;
    int bottom;
} RECT;

typedef struct tagNMHDR
{
    HWND hwndFrom;
    ULONG_PTR idFrom;
    UINT code;
} NMHDR;

typedef struct tagNMTTDISPINFOA
{
    NMHDR hdr;
    char *lpszText;
    char szText[80];
    HANDLE hinst;
    UINT uFlags;
    LPARAM lParam;
} NMTTDISPINFOA;

typedef struct tagNMTBHOTITEM
{
    NMHDR hdr;
    int idOld;
    int idNew;
    DWORD dwFlags;
} NMTBHOTITEM;

typedef struct tagNMLISTVIEW
{
    NMHDR hdr;
    int iItem;
    int iSubItem;
    UINT uNewState;
    UINT uOldState;
    UINT uChanged;
    long ptAction_x;
    long ptAction_y;
    LONG lParam;
} NMLISTVIEW;

typedef struct win_proc_params
{
    WNDPROC func;
    HWND hwnd;
    UINT msg;
    WPARAM wparam;
    LPARAM lparam;
    BOOL ansi;
    BOOL ansi_dst;
    enum wm_char_mapping mapping;
    UINT dpi_context;
    WNDPROC procA;
    WNDPROC procW;
} win_proc_params;

typedef struct _RTL_BITMAP {
    ULONG SizeOfBitMap;
    ULONG *Buffer;
} RTL_BITMAP;

typedef struct _RTL_CRITICAL_SECTION {
    void *DebugInfo;
    LONG LockCount;
    LONG RecursionCount;
    HANDLE OwningThread;
    HANDLE LockSemaphore;
    unsigned long long SpinCount;
} RTL_CRITICAL_SECTION;

typedef struct _SYSTEM_SERVICE_TABLE {
    ULONG_PTR *ServiceTable;
    ULONG_PTR *CounterTable;
    ULONG_PTR  ServiceLimit;
    BYTE      *ArgumentTable;
} SYSTEM_SERVICE_TABLE;

typedef NTSTATUS (__attribute__((stdcall)) *KERNEL_CALLBACK_PROC)(void *args, ULONG size);

typedef struct _MYOS_PEB_MIN {
    BYTE pad0[0x30];
    HANDLE ProcessHeap;
    BYTE pad1[0x20];
    KERNEL_CALLBACK_PROC *KernelCallbackTable;
} MYOS_PEB_MIN;

typedef struct _MYOS_TEB_MIN {
    BYTE pad[0x60];
    MYOS_PEB_MIN *Peb;
} MYOS_TEB_MIN;

#if defined(__aarch64__)
typedef struct __attribute__((aligned(16))) _MYOS_WINE_JUMP_BUFFER
{
    unsigned long long Frame;
    unsigned long long Reserved;
    unsigned long long X19, X20, X21, X22, X23, X24, X25, X26, X27, X28;
    unsigned long long Fp;
    unsigned long long Lr;
    unsigned long long Sp;
    unsigned long Fpcr;
    unsigned long Fpsr;
    double D[8];
} MYOS_WINE_JUMP_BUFFER;
#define MYOS_JMP_SP(j) ((j).Sp)
#define MYOS_JMP_IP(j) ((j).Lr)
#else
typedef struct __attribute__((aligned(16))) _MYOS_WINE_JUMP_BUFFER
{
    unsigned long long Frame;
    unsigned long long Rbx;
    unsigned long long Rsp;
    unsigned long long Rbp;
    unsigned long long Rsi;
    unsigned long long Rdi;
    unsigned long long R12;
    unsigned long long R13;
    unsigned long long R14;
    unsigned long long R15;
    unsigned long long Rip;
    unsigned long MxCsr;
    unsigned short FpCsr;
    unsigned short Spare;
    struct { unsigned long long Part[2]; } Xmm6;
    struct { unsigned long long Part[2]; } Xmm7;
    struct { unsigned long long Part[2]; } Xmm8;
    struct { unsigned long long Part[2]; } Xmm9;
    struct { unsigned long long Part[2]; } Xmm10;
    struct { unsigned long long Part[2]; } Xmm11;
    struct { unsigned long long Part[2]; } Xmm12;
    struct { unsigned long long Part[2]; } Xmm13;
    struct { unsigned long long Part[2]; } Xmm14;
    struct { unsigned long long Part[2]; } Xmm15;
} MYOS_WINE_JUMP_BUFFER;
#define MYOS_JMP_SP(j) ((j).Rsp)
#define MYOS_JMP_IP(j) ((j).Rip)
#endif

typedef struct _MYOS_CALLBACK_FRAME {
    MYOS_WINE_JUMP_BUFFER jump;
    NTSTATUS status;
    void *ret_ptr;
    ULONG ret_len;
    ULONG call_id;
    BYTE inline_ret[256];
} MYOS_CALLBACK_FRAME;

typedef struct _MYOS_CALLBACK_TLS {
    int depth;
    int extra_capacity;
    MYOS_CALLBACK_FRAME **extra_frames;
    MYOS_CALLBACK_FRAME inline_frames[MYOS_CALLBACK_INLINE_DEPTH];
} MYOS_CALLBACK_TLS;

typedef struct _MYOS_CALLBACK_THREAD_STATE {
    int tid;
    MYOS_CALLBACK_TLS tls;
} MYOS_CALLBACK_THREAD_STATE;

typedef struct _MYOS_MSG_MIN
{
    HWND hwnd;
    UINT message;
    UINT padding;
    WPARAM wParam;
    LPARAM lParam;
} MYOS_MSG_MIN;

typedef struct _MYOS_WMCHAR_CACHE
{
    BYTE lead_byte[WMCHAR_MAP_COUNT];
    BYTE padding;
    MYOS_MSG_MIN get_msg;
} MYOS_WMCHAR_CACHE;

extern NTSTATUS __attribute__((cdecl)) DbgPrint(const char *fmt, ...);
extern void __attribute__((stdcall)) RtlInitializeBitMap(RTL_BITMAP *bits, ULONG *buf, ULONG size);
extern void __attribute__((stdcall)) RtlSetBits(RTL_BITMAP *bits, ULONG start, ULONG count);
extern NTSTATUS __attribute__((stdcall)) RtlEnterCriticalSection(RTL_CRITICAL_SECTION *crit);
extern NTSTATUS __attribute__((stdcall)) RtlLeaveCriticalSection(RTL_CRITICAL_SECTION *crit);
extern HANDLE __attribute__((stdcall)) RtlCreateHeap(
    ULONG flags, void *addr, unsigned long long total_size,
    unsigned long long commit_size, void *lock, void *params);
extern void * __attribute__((stdcall)) NtCurrentTeb(void);
extern void * __attribute__((stdcall)) RtlAllocateHeap(HANDLE heap, ULONG flags, size_t size);
extern BOOLEAN __attribute__((stdcall)) RtlFreeHeap(HANDLE heap, ULONG flags, void *ptr);
extern int NTDLL__setjmpex(void *buf, void *frame);
extern void NTDLL_longjmp(void *buf, int retval);
extern void *memcpy(void *dst, const void *src, size_t len);
extern void *memset(void *dst, int value, size_t len);

static RTL_CRITICAL_SECTION myos_peb_lock = { 0, -1, 0, 0, 0, 0 };
static RTL_CRITICAL_SECTION myos_loader_lock = { 0, -1, 0, 0, 0, 0 };
static RTL_BITMAP myos_tls_bitmap;
static RTL_BITMAP myos_tls_expansion_bitmap;
static HANDLE myos_process_heaps[1];
static int myos_loader_init_done;
static MYOS_CALLBACK_THREAD_STATE **myos_callback_threads;
static int myos_callback_thread_count;
static int myos_callback_thread_capacity;
static volatile LONG myos_callback_thread_lock;
static ULONG myos_callback_next_id;

static void myos_callback_lock(void)
{
    while (__sync_lock_test_and_set(&myos_callback_thread_lock, 1))
        myos_task_yield();
}

static void myos_callback_unlock(void)
{
    __sync_lock_release(&myos_callback_thread_lock);
}

static int myos_callback_current_tid(MYOS_TEB_MIN *teb)
{
    int tid = 0;

    if (teb)
        tid = (int)(intptr_t)*(void **)((BYTE *)teb + 0x48);
    if (tid <= 0)
        tid = myos_thread_self();
    return tid;
}

static MYOS_CALLBACK_TLS *myos_callback_get_tls(MYOS_TEB_MIN *teb, MYOS_PEB_MIN *peb)
{
    MYOS_CALLBACK_THREAD_STATE **new_threads;
    MYOS_CALLBACK_THREAD_STATE *state;
    HANDLE heap = peb ? peb->ProcessHeap : NULL;
    int tid = myos_callback_current_tid(teb);
    int new_capacity;
    int i;

    if (tid <= 0 || !heap) return NULL;

    myos_callback_lock();

    for (i = 0; i < myos_callback_thread_count; i++)
    {
        state = myos_callback_threads[i];
        if (state && state->tid == tid)
        {
            myos_callback_unlock();
            return &state->tls;
        }
    }

    if (myos_callback_thread_count >= myos_callback_thread_capacity)
    {
        new_capacity = myos_callback_thread_capacity ? myos_callback_thread_capacity * 2 : 8;
        new_threads = RtlAllocateHeap( heap, 0, (size_t)new_capacity * sizeof(*new_threads) );
        if (!new_threads)
        {
            myos_callback_unlock();
            return NULL;
        }
        for (i = 0; i < myos_callback_thread_count; i++)
            new_threads[i] = myos_callback_threads[i];
        for (; i < new_capacity; i++)
            new_threads[i] = NULL;
        if (myos_callback_threads)
            RtlFreeHeap( heap, 0, myos_callback_threads );
        myos_callback_threads = new_threads;
        myos_callback_thread_capacity = new_capacity;
    }

    state = RtlAllocateHeap( heap, 0, sizeof(*state) );
    if (!state)
    {
        myos_callback_unlock();
        return NULL;
    }
    memset( state, 0, sizeof(*state) );
    state->tid = tid;
    myos_callback_threads[myos_callback_thread_count++] = state;

    myos_callback_unlock();
    return &state->tls;
}

static MYOS_CALLBACK_FRAME *myos_callback_existing_frame( MYOS_CALLBACK_TLS *tls, int depth )
{
    int idx;

    if (depth < 0) return NULL;
    if (depth < MYOS_CALLBACK_INLINE_DEPTH) return &tls->inline_frames[depth];

    idx = depth - MYOS_CALLBACK_INLINE_DEPTH;
    if (!tls->extra_frames || idx >= tls->extra_capacity) return NULL;
    return tls->extra_frames[idx];
}

static NTSTATUS myos_callback_get_frame( MYOS_CALLBACK_TLS *tls, MYOS_PEB_MIN *peb,
                                         int depth, MYOS_CALLBACK_FRAME **frame )
{
    MYOS_CALLBACK_FRAME **new_frames;
    int new_capacity;
    int idx;
    int i;
    HANDLE heap;

    *frame = NULL;
    if (depth < 0) return STATUS_INVALID_PARAMETER;
    if (depth < MYOS_CALLBACK_INLINE_DEPTH)
    {
        *frame = &tls->inline_frames[depth];
        return STATUS_SUCCESS;
    }

    idx = depth - MYOS_CALLBACK_INLINE_DEPTH;
    heap = peb ? peb->ProcessHeap : NULL;
    if (!heap) return STATUS_NO_MEMORY;

    if (idx >= tls->extra_capacity)
    {
        new_capacity = tls->extra_capacity ? tls->extra_capacity : MYOS_CALLBACK_INLINE_DEPTH;
        while (idx >= new_capacity)
        {
            if (new_capacity > 0x40000000) return STATUS_NO_MEMORY;
            new_capacity *= 2;
        }
        if ((size_t)new_capacity > ((size_t)-1) / sizeof(*new_frames)) return STATUS_NO_MEMORY;

        new_frames = RtlAllocateHeap( heap, 0, (size_t)new_capacity * sizeof(*new_frames) );
        if (!new_frames) return STATUS_NO_MEMORY;

        for (i = 0; i < tls->extra_capacity; i++) new_frames[i] = tls->extra_frames[i];
        for (; i < new_capacity; i++) new_frames[i] = NULL;

        if (tls->extra_frames) RtlFreeHeap( heap, 0, tls->extra_frames );
        tls->extra_frames = new_frames;
        tls->extra_capacity = new_capacity;
        WINE_CB_DBG("[WINE-CB] grew callback frame pointer table to %d extra entries\n", new_capacity);
    }

    if (!tls->extra_frames[idx])
    {
        tls->extra_frames[idx] = RtlAllocateHeap( heap, 0, sizeof(**tls->extra_frames) );
        if (!tls->extra_frames[idx]) return STATUS_NO_MEMORY;
        WINE_CB_DBG("[WINE-CB] allocated callback frame for depth %d\n", depth);
    }

    *frame = tls->extra_frames[idx];
    return STATUS_SUCCESS;
}

static void myos_sanitize_user32_wmchar_cache( ULONG id, const char *phase )
{
    MYOS_TEB_MIN *teb = (MYOS_TEB_MIN *)NtCurrentTeb();
    MYOS_WMCHAR_CACHE *cache;

    if (!teb) return;

    /* user32 GetMessageA()/PeekMessageA() may bypass NtUserGetMessage() and replay
     * wmchar_data->get_msg directly, but that cache is only valid for a pending
     * DBCS WM_CHAR trailing byte. If callback/reentry corruption leaves any other
     * message there, apps can spin forever on the stale MSG. */
    cache = *(MYOS_WMCHAR_CACHE **)((BYTE *)teb + 0x840);
    if (!cache) return;
    if (!cache->get_msg.message || cache->get_msg.message == WM_CHAR) return;

    DbgPrint("[WINE-WMCHAR] clear phase=%s id=%lu cache=%p hwnd=%p msg=0x%x wp=0x%llx lp=%p\n",
             phase ? phase : "?", id, cache, cache->get_msg.hwnd, cache->get_msg.message,
             (unsigned long long)cache->get_msg.wParam, (void *)cache->get_msg.lParam);

    cache->get_msg.hwnd = 0;
    cache->get_msg.message = 0;
    cache->get_msg.wParam = 0;
    cache->get_msg.lParam = 0;
}

SYSTEM_SERVICE_TABLE KeServiceDescriptorTable[4] = {0};
static const char **myos_syscall_debug_names[4] = {0};
static const char **myos_usercall_debug_names = 0;
extern int __attribute__((stdcall)) myos_wine_add_service_table(uint64_t index, const void *funcs, uint64_t limit);

static void log_callwinproc_params( ULONG id, const void *args, ULONG len )
{
#if MYOS_WINE_CALLBACK_DEBUG
    const win_proc_params *params;

    if (id != 4 || !args || len < sizeof(*params)) return;
    params = (const win_proc_params *)args;

    DbgPrint("[WINE-CB4] msg=0x%x hwnd=%p wp=0x%llx lp=%p ansi=%d ansi_dst=%d map=%u func=%p procA=%p procW=%p len=%lu\n",
             params->msg, params->hwnd, (unsigned long long)params->wparam, (void *)params->lparam,
             params->ansi, params->ansi_dst, (unsigned)params->mapping,
             params->func, params->procA, params->procW, len);

    if (params->msg == 0x0401 /* SB_SETTEXTA */ ||
        params->msg == 0x0404 /* SB_SETPARTS */ ||
        params->msg == 0x1006 /* LVM_SETITEMA */ ||
        params->msg == 0x1007 /* LVM_INSERTITEMA */ ||
        params->msg == 0x101b /* LVM_INSERTCOLUMNA */)
    {
        DbgPrint("[WINE-CCTRL] msg=0x%x hwnd=%p wp=0x%llx lp=%p ansi=%d ansi_dst=%d map=%u len=%lu\n",
                 params->msg, params->hwnd, (unsigned long long)params->wparam, (void *)params->lparam,
                 params->ansi, params->ansi_dst, (unsigned)params->mapping, len);

        if (params->msg == 0x0401 && params->lparam)
        {
            const char *text = (const char *)params->lparam;
            DbgPrint("[WINE-SB] part=%llu text='%s'\n",
                     (unsigned long long)params->wparam, text);
        }
    }

    if (params->msg == WM_NOTIFY && params->lparam)
    {
        const NMHDR *hdr = (const NMHDR *)params->lparam;

        DbgPrint("[WINE-NMHDR] from=%p idFrom=0x%llx code=0x%x lparam=%p\n",
                 hdr->hwndFrom, (unsigned long long)hdr->idFrom, hdr->code, (void *)params->lparam);

        if (hdr->code == LVN_ITEMCHANGED)
        {
            const NMLISTVIEW *nmlv = (const NMLISTVIEW *)hdr;
            DbgPrint("[WINE-LVITEM] from=%p item=%d sub=%d old=0x%x new=0x%x changed=0x%x\n",
                     hdr->hwndFrom, nmlv->iItem, nmlv->iSubItem,
                     nmlv->uOldState, nmlv->uNewState, nmlv->uChanged);
        }
        else if (hdr->code == LVN_KEYDOWN)
        {
            DbgPrint("[WINE-LVKEY] from=%p lparam=%p\n", hdr->hwndFrom, (void *)params->lparam);
        }

        if (hdr->code == TTN_GETDISPINFOA)
        {
            const NMTTDISPINFOA *di = (const NMTTDISPINFOA *)hdr;

            DbgPrint("[WINE-TTN] text_ptr=%p uFlags=0x%x lParam=0x%llx szText0=0x%x szText1=0x%x\n",
                     di->lpszText, di->uFlags, (unsigned long long)di->lParam,
                     (unsigned char)di->szText[0], (unsigned char)di->szText[1]);
        }
        else if (hdr->code == TBN_HOTITEMCHANGE)
        {
            const NMTBHOTITEM *hot = (const NMTBHOTITEM *)hdr;

            DbgPrint("[WINE-TBHOT] old=0x%x new=0x%x flags=0x%x\n",
                     hot->idOld, hot->idNew, hot->dwFlags);
        }
    }
#else
    (void)id;
    (void)args;
    (void)len;
#endif
}

BOOLEAN __attribute__((stdcall)) KeAddSystemServiceTable( ULONG_PTR *funcs, ULONG_PTR *counters,
                                                          ULONG limit, BYTE *arguments, ULONG index )
{
    if (index >= 4) return FALSE;
    KeServiceDescriptorTable[index].ServiceTable  = funcs;
    KeServiceDescriptorTable[index].CounterTable  = counters;
    KeServiceDescriptorTable[index].ServiceLimit  = limit;
    KeServiceDescriptorTable[index].ArgumentTable = arguments;
    if (!myos_wine_add_service_table(index, funcs, limit))
    {
        DbgPrint("[WINE-SYSCALL] kernel mirror failed idx=%lu limit=%lu funcs=%p\n",
                 index, limit, funcs);
        return FALSE;
    }
    DbgPrint("[WINE-SYSCALL] KeAddSystemServiceTable idx=%lu limit=%lu funcs=%p args=%p\n",
             index, limit, funcs, arguments);
    return TRUE;
}

void __attribute__((stdcall)) ntdll_add_syscall_debug_info( UINT idx, const char **syscall_names,
                                                            const char **user_names )
{
    if (idx < 4) myos_syscall_debug_names[idx] = syscall_names;
#if defined(__aarch64__)
    { extern void myos_wine_syscall_trace_init(void); myos_wine_syscall_trace_init(); }
#endif
    myos_usercall_debug_names = user_names;
    (void)myos_usercall_debug_names;
}

NTSTATUS __attribute__((stdcall)) KeUserModeCallback( ULONG id, const void *args, ULONG len,
                                                      void **ret_ptr, ULONG *ret_len )
{
    MYOS_TEB_MIN *teb = (MYOS_TEB_MIN *)NtCurrentTeb();
    MYOS_PEB_MIN *peb = teb ? teb->Peb : NULL;
    KERNEL_CALLBACK_PROC *table = peb ? peb->KernelCallbackTable : NULL;
    MYOS_CALLBACK_TLS *tls;
    MYOS_CALLBACK_FRAME *frame;
    int depth;
    NTSTATUS status;

    if (ret_ptr) *ret_ptr = NULL;
    if (ret_len) *ret_len = 0;
    if (id == MYOS_NTUSER_INIT_BUILTIN_CLASSES)
        return STATUS_SUCCESS;
    if (!table) {
        DbgPrint("[WINE-CB] missing KernelCallbackTable id=%lu teb=%p peb=%p\n", id, teb, peb);
        return STATUS_INVALID_PARAMETER;
    }
    tls = myos_callback_get_tls( teb, peb );
    if (!tls)
    {
        DbgPrint("[WINE-CB] callback TLS allocation failed id=%lu teb=%p peb=%p\n", id, teb, peb);
        return STATUS_NO_MEMORY;
    }
    myos_sanitize_user32_wmchar_cache( id, "pre" );
    if (id == 4)
    {
        WINE_CB_DBG("[WINE-CB-OUT] enter id=%lu out_ret_ptr=%p out_ret_len=%p init_ptr=%p init_len=%lu\n",
                    id, ret_ptr, ret_len, ret_ptr ? *ret_ptr : NULL,
                    ret_len ? (unsigned long)*ret_len : 0);
    }
    depth = tls->depth;
    status = myos_callback_get_frame( tls, peb, depth, &frame );
    if (status)
    {
        DbgPrint("[WINE-CB] callback frame allocation failed status=0x%lx depth=%d id=%lu\n",
                 status, tls->depth, id);
        return status;
    }

    tls->depth++;
    frame->status = STATUS_SUCCESS;
    frame->ret_ptr = NULL;
    frame->ret_len = 0;
    frame->call_id = ++myos_callback_next_id;

    if (!NTDLL__setjmpex(&frame->jump, NULL)) {
        KERNEL_CALLBACK_PROC callback = table[id];
        if (!callback) {
            tls->depth--;
            DbgPrint("[WINE-CB] null callback id=%lu table=%p\n", id, table);
            return STATUS_INVALID_PARAMETER;
        }
        log_callwinproc_params( id, args, len );
        WINE_CB_DBG("[WINE-JMP] save depth=%d cbid=%lu frame=%p rsp=%p rip=%p\n",
                    depth, frame->call_id, (void *)(ULONG_PTR)frame->jump.Frame,
                    (void *)(ULONG_PTR)MYOS_JMP_SP(frame->jump), (void *)(ULONG_PTR)MYOS_JMP_IP(frame->jump));
        WINE_CB_DBG("[WINE-CB] enter depth=%d cbid=%lu id=%lu cb=%p args=%p len=%lu teb=%p peb=%p\n",
                    depth, frame->call_id, id, callback, args, len, teb, peb);
        status = callback((void *)args, len);
        myos_sanitize_user32_wmchar_cache( id, "direct" );
        frame = myos_callback_existing_frame( tls, depth );
        tls->depth--;
        WINE_CB_DBG("[WINE-CB] direct-return depth=%d cbid=%lu id=%lu status=0x%lx\n",
                    depth, frame ? frame->call_id : 0, id, status);
        return status;
    }

    frame = myos_callback_existing_frame( tls, depth );
    if (!frame) return STATUS_NO_CALLBACK_ACTIVE;
    status = frame->status;
    if (ret_ptr) *ret_ptr = frame->ret_ptr;
    if (ret_len) *ret_len = frame->ret_len;
    myos_sanitize_user32_wmchar_cache( id, "return" );
    WINE_CB_DBG("[WINE-JMP] resume depth=%d cbid=%lu frame=%p rsp=%p rip=%p status=0x%lx\n",
                depth, frame->call_id, (void *)(ULONG_PTR)frame->jump.Frame,
                (void *)(ULONG_PTR)MYOS_JMP_SP(frame->jump), (void *)(ULONG_PTR)MYOS_JMP_IP(frame->jump),
                status);
    if (id == 4)
    {
        WINE_CB_DBG("[WINE-CB-OUT] return cbid=%lu id=%lu out_ret_ptr=%p out_ret_len=%p final_ptr=%p final_len=%lu tls_ptr=%p tls_len=%lu\n",
                    frame->call_id, id, ret_ptr, ret_len, ret_ptr ? *ret_ptr : NULL,
                    ret_len ? (unsigned long)*ret_len : 0,
                    frame->ret_ptr, (unsigned long)frame->ret_len);
    }
    WINE_CB_DBG("[WINE-CB] return depth=%d cbid=%lu id=%lu status=0x%lx ret_ptr=%p ret_len=%lu\n",
                depth, frame->call_id, id, status, frame->ret_ptr, frame->ret_len);
    tls->depth--;
    return status;
}

NTSTATUS __attribute__((stdcall)) NtCallbackReturn( void *ret_ptr, ULONG ret_len, NTSTATUS status )
{
    MYOS_TEB_MIN *teb = (MYOS_TEB_MIN *)NtCurrentTeb();
    MYOS_PEB_MIN *peb = teb ? teb->Peb : NULL;
    MYOS_CALLBACK_TLS *tls = myos_callback_get_tls( teb, peb );
    MYOS_CALLBACK_FRAME *frame;
    int depth;

    if (!tls) return STATUS_NO_CALLBACK_ACTIVE;
    depth = tls->depth - 1;

    if (depth < 0) return STATUS_NO_CALLBACK_ACTIVE;

    frame = myos_callback_existing_frame( tls, depth );
    if (!frame) return STATUS_NO_CALLBACK_ACTIVE;
    frame->status = status;
    frame->ret_len = ret_len;
    frame->ret_ptr = NULL;
    WINE_CB_DBG("[WINE-CB] NtCallbackReturn depth=%d cbid=%lu status=0x%lx ret_ptr=%p ret_len=%lu teb=%p peb=%p\n",
                depth, frame->call_id, status, ret_ptr, ret_len, teb, peb);

    if (ret_ptr && ret_len) {
        if (ret_len <= sizeof(frame->inline_ret)) {
            memcpy(frame->inline_ret, ret_ptr, ret_len);
            frame->ret_ptr = frame->inline_ret;
        } else if (peb && peb->ProcessHeap) {
            void *copy = RtlAllocateHeap(peb->ProcessHeap, 0, ret_len);
            if (!copy) {
                frame->status = STATUS_BUFFER_TOO_SMALL;
                frame->ret_len = 0;
            } else {
                memcpy(copy, ret_ptr, ret_len);
                frame->ret_ptr = copy;
            }
        } else {
            frame->status = STATUS_BUFFER_TOO_SMALL;
            frame->ret_len = 0;
        }
    }
    WINE_CB_DBG("[WINE-CB-RET] depth=%d cbid=%lu stored_ptr=%p stored_len=%lu inline=%p src=%p src_len=%lu\n",
                depth, frame->call_id, frame->ret_ptr, (unsigned long)frame->ret_len,
                frame->inline_ret, ret_ptr, (unsigned long)ret_len);

    NTDLL_longjmp(&frame->jump, 1);
    return STATUS_SUCCESS;
}

#if defined(__aarch64__)
/* ARM64: Wine's PE syscall stubs are  mov x8,#id ; mov x9,x30 ; ldr x16,[__wine_syscall_dispatcher] ;
 * blr x16 ; ret  (verified on the Wine 11.6 win32u.dll build).  Arguments are still in
 * x0-x7 / [sp] exactly as the caller passed them, so after the table lookup we
 * just branch to the target; its `ret` goes back into the stub.  Table index =
 * (id >> 12) & 3, 32 bytes per SYSTEM_SERVICE_TABLE (ServiceTable at +0,
 * ServiceLimit at +16). */
/* a C function called from assembly: ARM64EC objects name the function itself '#name' */
#ifdef MYOS_ARM64EC
#define MYOS_ASM_CFUNC(n) "\"#" n "\""
#else
#define MYOS_ASM_CFUNC(n) n
#endif
void __attribute__((stdcall)) myos_wine_syscall_missing_log( ULONG raw_id, ULONG table_off, ULONG ordinal );
/* `set MYOS_SYSCALL_TRACE=1` (2 = win32u calls only): "[WSYS] tid id name(a0, a1, a2)" for every
 * call that goes through the Wine system call dispatcher (the win32u stubs, the x86-64
 * emulator's native calls).  Read once per process in myos_wine_syscall_trace_init(). */
int myos_wine_syscall_trace_on;
int __attribute__((cdecl)) snprintf(char *buf, unsigned long long size, const char *fmt, ...);
void myos_wine_syscall_trace_init(void)
{
    extern const char *myos_getenv(const char *key);
    const char *v = myos_getenv("MYOS_SYSCALL_TRACE");
    if (v && v[0] >= '1' && v[0] <= '9') myos_wine_syscall_trace_on = v[0] - '0';
}
void myos_wine_syscall_trace_log( unsigned int id, unsigned long long a0, unsigned long long a1, unsigned long long a2 )
{
    unsigned int idx = (id >> 12) & 3, ord = id & 0xfff;
    const char *name = "?";
    unsigned long long teb;
    char line[160];
    if (myos_wine_syscall_trace_on == 2 && idx != 1) return;
    if (myos_syscall_debug_names[idx] && ord < KeServiceDescriptorTable[idx].ServiceLimit && myos_syscall_debug_names[idx][ord])
        name = myos_syscall_debug_names[idx][ord];
    __asm__("mov %0, x18" : "=r"(teb));   /* the TEB address tells the threads apart */
    snprintf(line, sizeof(line), "[WSYS] %llx %x %s(%llx, %llx, %llx)\n", teb, id, name, a0, a1, a2);
    myos_print(line);
}

__attribute__((naked)) void myos_wine_syscall_dispatcher(void)
{
    __asm__ volatile(
        "mov x30, x9\n\t"                /* the stub saved the caller LR in x9: return straight to it */
        "lsr w9, w8, #12\n\t"
        "and w9, w9, #3\n\t"
        "adrp x10, KeServiceDescriptorTable\n\t"
        "add x10, x10, :lo12:KeServiceDescriptorTable\n\t"
        "add x10, x10, x9, lsl #5\n\t"
        "and w11, w8, #0xfff\n\t"          /* ordinal */
        "ldr x12, [x10, #16]\n\t"          /* ServiceLimit */
        "cmp x11, x12\n\t"
        "b.hs 1f\n\t"
        "ldr x12, [x10]\n\t"               /* ServiceTable */
        "cbz x12, 1f\n\t"
        "ldr x12, [x12, x11, lsl #3]\n\t"
        "cbz x12, 1f\n\t"
        "adrp x13, myos_wine_syscall_trace_on\n\t"
        "ldr w13, [x13, :lo12:myos_wine_syscall_trace_on]\n\t"
        "cbnz w13, 2f\n\t"
        "br x12\n\t"
        "2:\n\t"                           /* MYOS_SYSCALL_TRACE: one line per call */
        "stp x29, x30, [sp, #-96]!\n\t"
        "mov x29, sp\n\t"
        "stp x0, x1, [sp, #16]\n\t"
        "stp x2, x3, [sp, #32]\n\t"
        "stp x4, x5, [sp, #48]\n\t"
        "stp x6, x7, [sp, #64]\n\t"
        "stp x8, x12, [sp, #80]\n\t"
        "mov x3, x2\n\t"
        "mov x2, x1\n\t"
        "mov x1, x0\n\t"
        "mov w0, w8\n\t"
        "bl " MYOS_ASM_CFUNC("myos_wine_syscall_trace_log") "\n\t"
        "ldp x0, x1, [sp, #16]\n\t"
        "ldp x2, x3, [sp, #32]\n\t"
        "ldp x4, x5, [sp, #48]\n\t"
        "ldp x6, x7, [sp, #64]\n\t"
        "ldp x8, x12, [sp, #80]\n\t"
        "ldp x29, x30, [sp], #96\n\t"
        "br x12\n\t"
        "1:\n\t"
        "stp x29, x30, [sp, #-16]!\n\t"
        "mov x29, sp\n\t"
        "mov w0, w8\n\t"                   /* raw syscall id */
        "lsl w1, w9, #4\n\t"               /* table offset marker (idx * 16, like Wine x64) */
        "mov w2, w11\n\t"                  /* ordinal */
        "bl " MYOS_ASM_CFUNC("myos_wine_syscall_missing_log") "\n\t"
        "ldp x29, x30, [sp], #16\n\t"
        "movz w0, #0x0002\n\t"
        "movk w0, #0xC000, lsl #16\n\t"    /* STATUS_NOT_IMPLEMENTED */
        "ret\n\t");
}
#else
__attribute__((naked)) void myos_wine_syscall_dispatcher(void)
{
    __asm__ volatile(
        ".intel_syntax noprefix\n\t"
        "mov r10d, eax\n\t"              /* raw syscall id */
        "mov r11d, eax\n\t"
        "shr r11d, 8\n\t"
        "and r11d, 0x30\n\t"             /* table offset marker like Wine x64 */
        "lea rax, [rip + KeServiceDescriptorTable]\n\t"
        "lea rax, [rax + r11 * 2]\n\t"   /* SYSTEM_SERVICE_TABLE is 32 bytes */
        "mov edx, r10d\n\t"
        "and edx, 0x0fff\n\t"            /* ordinal */
        "cmp rdx, qword ptr [rax + 16]\n\t"
        "jae 1f\n\t"
        "mov rax, qword ptr [rax]\n\t"
        "test rax, rax\n\t"
        "je 1f\n\t"
        "mov rax, qword ptr [rax + rdx * 8]\n\t"
        "test rax, rax\n\t"
        "je 1f\n\t"
        "jmp rax\n\t"
        "1:\n\t"
        "push r11\n\t"
        "push r10\n\t"
        "push rcx\n\t"
        "push rdx\n\t"
        "push r8\n\t"
        "push r9\n\t"
        "mov ecx, r10d\n\t"              /* raw syscall id */
        "mov r8d, edx\n\t"               /* ordinal */
        "mov edx, r11d\n\t"              /* table offset marker */
        "call myos_wine_syscall_missing_log\n\t"
        "pop r9\n\t"
        "pop r8\n\t"
        "pop rdx\n\t"
        "pop rcx\n\t"
        "pop r10\n\t"
        "pop r11\n\t"
        "mov eax, 0xC0000002\n\t"
        "ret\n\t"
        ".att_syntax prefix\n\t"
    );
}

/* The calls of win32u.dll without the way through the kernel: its functions are code of this process (win32u_myos.dll), and a window with
 * controls makes hundreds of thousands of calls while it comes up (150 ns each).  build/win32u_stubs.py has turned the stubs' "call through
 * 0x7FFE1000" into a jump through 0x7FFE1008; they take it when the kernel has set 0x7FFE1060 (pe_loader.c: this pointer goes there).
 * eax = the call's number; the arguments and the return address are where the function expects them.  What is not in the table takes the
 * way through the kernel, which says so in its log. */
__attribute__((naked)) void myos_win32u_direct(void)
{
    __asm__ volatile(
        ".intel_syntax noprefix\n\t"
        "and eax, 0x0fff\n\t"
        "lea r11, [rip + KeServiceDescriptorTable + 32]\n\t"
        "mov r10d, eax\n\t"
        "cmp r10, qword ptr [r11 + 16]\n\t"
        "jae 1f\n\t"
        "mov r11, qword ptr [r11]\n\t"
        "test r11, r11\n\t"
        "je 1f\n\t"
        "mov r11, qword ptr [r11 + r10 * 8]\n\t"
        "test r11, r11\n\t"
        "je 1f\n\t"
        "jmp r11\n\t"
        "1:\n\t"
        "or eax, 0x1000\n\t"
        "mov r10, rcx\n\t"
        "syscall\n\t"
        "ret\n\t"
        ".att_syntax prefix\n\t"
    );
}
void *__myos_win32u_direct = myos_win32u_direct;
#endif

void __attribute__((stdcall)) myos_wine_syscall_missing_log( ULONG raw_id, ULONG table_off, ULONG ordinal )
{
    static ULONG logged[4];
    ULONG idx = (raw_id >> 12) & 3;
    if (idx >= 4) idx = 0;
    if (logged[idx]++ < 16)
        DbgPrint("[WINE-SYSCALL] missing dispatch raw=0x%lx off=0x%lx idx=%lu ord=%lu table=%p limit=%lu\n",
                 raw_id, table_off, idx, ordinal,
                 KeServiceDescriptorTable[idx].ServiceTable,
                 (ULONG)KeServiceDescriptorTable[idx].ServiceLimit);
}

/* ============================================================================
 * user_shared_data global
 * ============================================================================ */

/* KUSER_SHARED_DATA — minimal version */
struct _KUSER_SHARED_DATA {
    ULONG TickCountLowDeprecated;
    ULONG TickCountMultiplier;
    volatile unsigned long long InterruptTime;
    volatile unsigned long long SystemTime;
    volatile unsigned long long TimeZoneBias;
    /* ... many more fields, but Wine only accesses a few */
    char _padding[4096]; /* fill to page size */
};

static struct _KUSER_SHARED_DATA _user_shared_data_instance = {0};
struct _KUSER_SHARED_DATA *user_shared_data = &_user_shared_data_instance;

/* ============================================================================
 * Locale/codepage stubs (from Wine's locale.c — simplified)
 * ============================================================================ */

/* RtlAnsiCharToUnicodeChar — convert single ANSI char to Unicode */
static int myos_wine_unicode_convert(uint32_t op, uint32_t codepage,
                                     void *dst, ULONG dst_len, ULONG *result_len,
                                     const void *src, ULONG src_len)
{
    myos_unicode_convert_req_t req;
    uint32_t out_len = 0;

    req.op = op;
    req.codepage = codepage;
    req.src = src;
    req.src_len = (uint32_t)src_len;
    req.dst = dst;
    req.dst_len = (uint32_t)dst_len;
    req.result_len = &out_len;

    if (myos_unicode_convert(&req) != 0)
        return 0;

    if (result_len)
        *result_len = (ULONG)out_len;
    return 1;
}

WCHAR __attribute__((stdcall)) RtlAnsiCharToUnicodeChar(char **ansi) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlAnsiCharToUnicodeChar"); DBG_ARG_STR("ansi", ansi); DBG_END_ARGS();
    unsigned char c = (unsigned char)**ansi;
    WCHAR wc = 0;
    ULONG out_len = 0;
    (*ansi)++;
    if (myos_wine_unicode_convert(MYOS_UNICODE_OP_MB_TO_WC, MYOS_UNICODE_CP_ACP,
                                  &wc, sizeof(wc), &out_len, &c, 1) &&
        out_len == sizeof(wc))
        return wc;
    return (WCHAR)c;
}

/* Codepage conversion — simplified ASCII-only implementations */
NTSTATUS __attribute__((stdcall)) RtlUnicodeToMultiByteN(
    char *dst, ULONG dst_len, ULONG *result_len,
    const WCHAR *src, ULONG src_len)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlUnicodeToMultiByteN");
    DBG_ARG_STR("dst", dst);
    DBG_SEP(); DBG_ARG_UINT("dst_len", dst_len);
    DBG_SEP(); DBG_ARG_HEX("result_len", result_len);
    DBG_SEP(); DBG_ARG_WSTR("src", src);
    DBG_SEP(); DBG_ARG_UINT("src_len", src_len);
    DBG_END_ARGS();
    if (myos_wine_unicode_convert(MYOS_UNICODE_OP_WC_TO_MB, MYOS_UNICODE_CP_ACP,
                                  dst, dst_len, result_len, src, src_len))
        return STATUS_SUCCESS;

    ULONG i, len = src_len / sizeof(WCHAR);
    if (len > dst_len) len = dst_len;
    for (i = 0; i < len; i++)
        dst[i] = (src[i] < 128) ? (char)src[i] : '?';
    if (result_len) *result_len = len;
    return STATUS_SUCCESS;
}

NTSTATUS __attribute__((stdcall)) RtlMultiByteToUnicodeN(
    WCHAR *dst, ULONG dst_len, ULONG *result_len,
    const char *src, ULONG src_len)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlMultiByteToUnicodeN");
    DBG_ARG_WSTR("dst", dst);
    DBG_SEP(); DBG_ARG_UINT("dst_len", dst_len);
    DBG_SEP(); DBG_ARG_HEX("result_len", result_len);
    DBG_SEP(); DBG_ARG_STR("src", src);
    DBG_SEP(); DBG_ARG_UINT("src_len", src_len);
    DBG_END_ARGS();
    if (myos_wine_unicode_convert(MYOS_UNICODE_OP_MB_TO_WC, MYOS_UNICODE_CP_ACP,
                                  dst, dst_len, result_len, src, src_len))
        return STATUS_SUCCESS;

    ULONG i, len = src_len;
    ULONG max_wchars = dst_len / sizeof(WCHAR);
    if (len > max_wchars) len = max_wchars;
    for (i = 0; i < len; i++)
        dst[i] = (WCHAR)(unsigned char)src[i];
    if (result_len) *result_len = len * sizeof(WCHAR);
    return STATUS_SUCCESS;
}

NTSTATUS __attribute__((stdcall)) RtlUpcaseUnicodeToMultiByteN(
    char *dst, ULONG dst_len, ULONG *result_len,
    const WCHAR *src, ULONG src_len)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlUpcaseUnicodeToMultiByteN");
    DBG_ARG_STR("dst", dst);
    DBG_SEP(); DBG_ARG_UINT("dst_len", dst_len);
    DBG_SEP(); DBG_ARG_HEX("result_len", result_len);
    DBG_SEP(); DBG_ARG_WSTR("src", src);
    DBG_SEP(); DBG_ARG_UINT("src_len", src_len);
    DBG_END_ARGS();
    if (myos_wine_unicode_convert(MYOS_UNICODE_OP_UPCASE_WC_TO_MB, MYOS_UNICODE_CP_ACP,
                                  dst, dst_len, result_len, src, src_len))
        return STATUS_SUCCESS;

    ULONG i, len = src_len / sizeof(WCHAR);
    if (len > dst_len) len = dst_len;
    for (i = 0; i < len; i++) {
        WCHAR c = src[i];
        if (c >= 'a' && c <= 'z') c -= 32;
        dst[i] = (c < 128) ? (char)c : '?';
    }
    if (result_len) *result_len = len;
    return STATUS_SUCCESS;
}

/* OEM = ANSI for our purposes */
NTSTATUS __attribute__((stdcall)) RtlUnicodeToOemN(
    char *dst, ULONG dst_len, ULONG *result_len,
    const WCHAR *src, ULONG src_len)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlUnicodeToOemN");
    DBG_ARG_STR("dst", dst);
    DBG_SEP(); DBG_ARG_UINT("dst_len", dst_len);
    DBG_SEP(); DBG_ARG_HEX("result_len", result_len);
    DBG_SEP(); DBG_ARG_WSTR("src", src);
    DBG_SEP(); DBG_ARG_UINT("src_len", src_len);
    DBG_END_ARGS();
    if (myos_wine_unicode_convert(MYOS_UNICODE_OP_WC_TO_MB, MYOS_UNICODE_CP_OEM,
                                  dst, dst_len, result_len, src, src_len))
        return STATUS_SUCCESS;
    return RtlUnicodeToMultiByteN(dst, dst_len, result_len, src, src_len);
}

NTSTATUS __attribute__((stdcall)) RtlOemToUnicodeN(
    WCHAR *dst, ULONG dst_len, ULONG *result_len,
    const char *src, ULONG src_len)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlOemToUnicodeN");
    DBG_ARG_WSTR("dst", dst);
    DBG_SEP(); DBG_ARG_UINT("dst_len", dst_len);
    DBG_SEP(); DBG_ARG_HEX("result_len", result_len);
    DBG_SEP(); DBG_ARG_STR("src", src);
    DBG_SEP(); DBG_ARG_UINT("src_len", src_len);
    DBG_END_ARGS();
    if (myos_wine_unicode_convert(MYOS_UNICODE_OP_MB_TO_WC, MYOS_UNICODE_CP_OEM,
                                  dst, dst_len, result_len, src, src_len))
        return STATUS_SUCCESS;
    return RtlMultiByteToUnicodeN(dst, dst_len, result_len, src, src_len);
}

NTSTATUS __attribute__((stdcall)) RtlUpcaseUnicodeToOemN(
    char *dst, ULONG dst_len, ULONG *result_len,
    const WCHAR *src, ULONG src_len)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlUpcaseUnicodeToOemN");
    DBG_ARG_STR("dst", dst);
    DBG_SEP(); DBG_ARG_UINT("dst_len", dst_len);
    DBG_SEP(); DBG_ARG_HEX("result_len", result_len);
    DBG_SEP(); DBG_ARG_WSTR("src", src);
    DBG_SEP(); DBG_ARG_UINT("src_len", src_len);
    DBG_END_ARGS();
    if (myos_wine_unicode_convert(MYOS_UNICODE_OP_UPCASE_WC_TO_MB, MYOS_UNICODE_CP_OEM,
                                  dst, dst_len, result_len, src, src_len))
        return STATUS_SUCCESS;
    return RtlUpcaseUnicodeToMultiByteN(dst, dst_len, result_len, src, src_len);
}

ULONG __attribute__((stdcall)) RtlUnicodeStringToOemSize(const void *str)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlUnicodeStringToOemSize"); DBG_ARG_HEX("str", str); DBG_END_ARGS();
    /* UNICODE_STRING: { USHORT Length, USHORT MaxLength, WCHAR *Buffer } */
    const USHORT *us = (const USHORT *)str;
    return us[0] / sizeof(WCHAR) + 1; /* Length in bytes / 2 + null */
}

ULONG __attribute__((stdcall)) RtlOemStringToUnicodeSize(const void *str)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlOemStringToUnicodeSize"); DBG_ARG_HEX("str", str); DBG_END_ARGS();
    /* ANSI_STRING: { USHORT Length, USHORT MaxLength, char *Buffer } */
    const USHORT *as = (const USHORT *)str;
    return (as[0] + 1) * sizeof(WCHAR);
}

/* Compare unicode strings */
int __attribute__((stdcall)) RtlCompareUnicodeStrings(
    const WCHAR *s1, unsigned int len1,
    const WCHAR *s2, unsigned int len2,
    BOOL case_insensitive)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlCompareUnicodeStrings");
    DBG_ARG_WSTR("s1", s1);
    DBG_SEP(); DBG_ARG_HEX("len1", len1);
    DBG_SEP(); DBG_ARG_WSTR("s2", s2);
    DBG_SEP(); DBG_ARG_HEX("len2", len2);
    DBG_SEP(); DBG_ARG_UINT("case_insensitive", case_insensitive);
    DBG_END_ARGS();
    int32_t kernel_result = 0;
    myos_unicode_compare_req_t req;
    req.left = s1;
    req.left_len = len1;
    req.right = s2;
    req.right_len = len2;
    req.flags = case_insensitive ? MYOS_UNICODE_COMPARE_IGNORECASE : 0;
    req.result = &kernel_result;
    if (myos_unicode_compare(&req) == 0)
        return (int)kernel_result;

    unsigned int i;
    unsigned int min_len = (len1 < len2) ? len1 : len2;
    for (i = 0; i < min_len; i++) {
        WCHAR c1 = s1[i], c2 = s2[i];
        if (case_insensitive) {
            if (c1 >= 'A' && c1 <= 'Z') c1 += 32;
            if (c2 >= 'A' && c2 <= 'Z') c2 += 32;
        }
        if (c1 != c2) return (int)c1 - (int)c2;
    }
    return (int)len1 - (int)len2;
}

/* ============================================================================
 * Misc Rtl* stubs
 * ============================================================================ */

BOOL __attribute__((stdcall)) RtlDllShutdownInProgress(void) { return FALSE; }

/* Windows' global flag for heap debugging, from the environment (hex, inherited by child
 * processes): MYOS_HEAP_CHECK=70 = FLG_HEAP_ENABLE_TAIL_CHECK (0x10) | FLG_HEAP_ENABLE_FREE_CHECK
 * (0x20) | FLG_HEAP_VALIDATE_PARAMETERS (0x40).  Wine's heap then pads blocks with check
 * patterns, fills freed blocks and validates pointers, and reports damage as err:heap
 * (thread.c adds a [HEAP-ERR-BT] backtrace) close to where it happened. */
ULONG __attribute__((stdcall)) RtlGetNtGlobalFlags(void)
{
    static volatile ULONG cached = 0xffffffffu;
    if (cached == 0xffffffffu) {
        const char *e = myos_getenv("MYOS_HEAP_CHECK");
        ULONG v = 0;
        if (e) {
            if (e[0] == '0' && (e[1] == 'x' || e[1] == 'X')) e += 2;
            for (; *e; e++) {
                int d = (*e >= '0' && *e <= '9') ? *e - '0' : (*e >= 'a' && *e <= 'f') ? *e - 'a' + 10 :
                        (*e >= 'A' && *e <= 'F') ? *e - 'A' + 10 : -1;
                if (d < 0) break;
                v = v * 16 + (ULONG)d;
            }
        }
        cached = v;
    }
    return cached;
}

/* RtlImageNtHeader — provided by ntdll_myos_misc.c */

/* DbgBreakPoint — software breakpoint */
void __attribute__((stdcall)) DbgBreakPoint(void) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "DbgBreakPoint"); DBG_END_ARGS();
    /* INT3 */
    myos_arch_breakpoint();
}

/* DbgPrint/DbgPrintEx — provided by Wine's rtl.c */
NTSTATUS __attribute__((stdcall)) DbgPrompt(const char *out, char *in, ULONG in_len) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "DbgPrompt");
    DBG_ARG_STR("out", out);
    DBG_SEP(); DBG_ARG_STR("in", in);
    DBG_SEP(); DBG_ARG_UINT("in_len", in_len);
    DBG_END_ARGS();
    (void)out; (void)in; (void)in_len; return STATUS_NOT_IMPLEMENTED;
}

/* MESSAGE — Wine's error output for fatal messages */
void __attribute__((cdecl)) MESSAGE(const char *fmt, ...) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "MESSAGE"); DBG_ARG_STR("fmt", fmt); DBG_END_ARGS();
    (void)fmt; /* Silent on MyOS */
}

/* ============================================================================
 * CRT / string functions
 * ============================================================================ */

/* wcsnicmp — Wine's wcstring.c provides _wcsnicmp but not wcsnicmp */
extern int __attribute__((cdecl)) _wcsnicmp(const WCHAR *, const WCHAR *, unsigned long long);
int __attribute__((cdecl)) wcsnicmp(const WCHAR *s1, const WCHAR *s2, unsigned long long n) {
    return _wcsnicmp(s1, s2, n);
}

/* sprintf/swprintf — Wine's printf.c defines NTDLL_sprintf/NTDLL_swprintf
 * but Wine PE code calls sprintf/swprintf directly */
extern int NTDLL_sprintf(char *str, const char *format, ...);
extern int NTDLL_swprintf(WCHAR *str, const WCHAR *format, ...);
extern int _vsnwprintf(WCHAR *str, unsigned long long len, const WCHAR *format, __builtin_va_list args);

int __attribute__((cdecl)) sprintf(char *str, const char *format, ...) {
    /* Use vsprintf which is available from printf.c */
    __builtin_va_list args;
    __builtin_va_start(args, format);
    extern int vsprintf(char *, const char *, __builtin_va_list);
    int ret = vsprintf(str, format, args);
    __builtin_va_end(args);
    return ret;
}

int __attribute__((cdecl)) swprintf(WCHAR *str, unsigned long long size, const WCHAR *format, ...) {
    __builtin_va_list args;
    int ret;
    __builtin_va_start(args, format);
    ret = _vsnwprintf(str, size, format, args);
    __builtin_va_end(args);
    return ret;
}

/* RtlGetProcessHeap — return the default process heap handle
 * In Wine, this normally comes from TEB->PEB->ProcessHeap.
 * MyOS initially seeds that field with the readable sentinel page 0x6000.
 * When running with Wine's heap.c, that sentinel is not a usable heap handle,
 * so lazily create the real process heap on first access and store it back
 * into the PEB. */
HANDLE __attribute__((stdcall)) RtlGetProcessHeap(void) {
    /* TEB->ProcessEnvironmentBlock->ProcessHeap
     * TEB offset 0x60 = PEB pointer (on x86_64)
     * PEB offset 0x30 = ProcessHeap */
    void *teb = NtCurrentTeb();
    HANDLE heap;
    void *peb = *(void **)((char *)teb + 0x60);
    (void)teb;
    if (!peb) return NULL;
    heap = *(HANDLE *)((char *)peb + 0x30);

    /* the kernel's sentinel page (kernel/thread.h PE_HEAP_VA, 0x16000; 0x6000 before the null
     * page was freed in 2026-11), not a real Wine heap handle */
    if (!heap || heap == (HANDLE)(uintptr_t)0x16000 || heap == (HANDLE)(uintptr_t)0x6000)
    {
        heap = RtlCreateHeap( 0, NULL, 0, 0, NULL, NULL );
        if (heap) *(HANDLE *)((char *)peb + 0x30) = heap;
    }
    return heap;
}

/* __popcnt — population count (number of set bits) */
unsigned int __popcnt(unsigned int x) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "__popcnt"); DBG_ARG_HEX("x", x); DBG_END_ARGS();
    x = x - ((x >> 1) & 0x55555555);
    x = (x & 0x33333333) + ((x >> 2) & 0x33333333);
    return (((x + (x >> 4)) & 0x0F0F0F0F) * 0x01010101) >> 24;
}

/* ============================================================================
 * Crypto helpers (needed by sec.c / crypt.c)
 * ============================================================================ */

/* Minimal SHA-1 implementation */
typedef struct {
    uint32_t state[5];
    uint64_t count;
    unsigned char buffer[64];
} sha1_state;

void sha1_init(sha1_state *s) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "sha1_init"); DBG_ARG_HEX("s", s); DBG_END_ARGS();
    if (!s) return;
    s->state[0] = 0x67452301;
    s->state[1] = 0xEFCDAB89;
    s->state[2] = 0x98BADCFE;
    s->state[3] = 0x10325476;
    s->state[4] = 0xC3D2E1F0;
    s->count = 0;
    for (int i = 0; i < 64; i++) s->buffer[i] = 0;
}

int sha1_process(sha1_state *s, const unsigned char *data, unsigned long len) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "sha1_process");
    DBG_ARG_HEX("s", s);
    DBG_SEP(); DBG_ARG_HEX("data", data);
    DBG_SEP(); DBG_ARG_HEX("len", len);
    DBG_END_ARGS();
    (void)s; (void)data; (void)len;
    /* Stub — returns success but doesn't actually hash */
    return 0;
}

int sha1_done(sha1_state *s, unsigned char *out) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "sha1_done"); DBG_ARG_HEX("s", s); DBG_SEP(); DBG_ARG_HEX("out", out); DBG_END_ARGS();
    if (s && out) {
        /* Return initial state as "hash" */
        for (int i = 0; i < 20; i++) out[i] = 0;
    }
    return 0;
}

/* Minimal SHA-256 implementation */
typedef struct {
    uint32_t state[8];
    uint64_t count;
    unsigned char buffer[64];
} sha256_state;

void sha256_init(sha256_state *s) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "sha256_init"); DBG_ARG_HEX("s", s); DBG_END_ARGS();
    if (!s) return;
    s->state[0] = 0x6a09e667;
    s->state[1] = 0xbb67ae85;
    s->count = 0;
    for (int i = 0; i < 64; i++) s->buffer[i] = 0;
}

int sha256_process(sha256_state *s, const unsigned char *data, unsigned long len) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "sha256_process");
    DBG_ARG_HEX("s", s);
    DBG_SEP(); DBG_ARG_HEX("data", data);
    DBG_SEP(); DBG_ARG_HEX("len", len);
    DBG_END_ARGS();
    (void)s; (void)data; (void)len;
    return 0;
}

int sha256_done(sha256_state *s, unsigned char *out) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "sha256_done"); DBG_ARG_HEX("s", s); DBG_SEP(); DBG_ARG_HEX("out", out); DBG_END_ARGS();
    if (s && out) {
        for (int i = 0; i < 32; i++) out[i] = 0;
    }
    return 0;
}

/* CRC32 update, with libtomcrypt's interface: Wine's rtl.c (RtlComputeCrc32) calls
 * crc32_update(&state, data, len) on a state that holds the running, not yet inverted value.
 * This used to take (crc, data, len) and return the result: the state was never changed and
 * RtlComputeCrc32 returned its initial value for any data (mspatcha refused every patch file,
 * "patch file crc32 failed"). */
typedef struct { unsigned int crc; } myos_crc32_state;
void crc32_update(myos_crc32_state *ctx, const unsigned char *data, unsigned long len) {
    unsigned int crc = ctx->crc;
    unsigned long i;
    int j;
    for (i = 0; i < len; i++) {
        crc ^= data[i];
        for (j = 0; j < 8; j++)
            crc = (crc & 1) ? (crc >> 1) ^ 0xEDB88320 : crc >> 1;
    }
    ctx->crc = crc;
}

/* ============================================================================
 * Additional stubs for newly compiled Wine PE files
 * ============================================================================ */

/* pWow64PrepareForException — global function pointer, NULL = no WoW64.
 * Must be a real symbol because signal_x86_64.c references it from assembly. */
void *pWow64PrepareForException = (void *)0;

/* snprintf — forward to _vsnprintf from Wine's printf.c */
extern int _vsnprintf(char *, unsigned long long, const char *, __builtin_va_list);
int __attribute__((cdecl)) snprintf(char *buf, unsigned long long size, const char *fmt, ...) {
    __builtin_va_list args;
    __builtin_va_start(args, fmt);
    int ret = _vsnprintf(buf, size, fmt, args);
    __builtin_va_end(args);
    return ret;
}

/* NtQuerySystemInformationEx — extended system info (process.c) */
NTSTATUS __attribute__((stdcall)) NtQuerySystemInformationEx(
    ULONG SystemInformationClass, void *Query, ULONG QueryLength,
    void *SystemInformation, ULONG SystemInformationLength, ULONG *ReturnLength)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtQuerySystemInformationEx");
    DBG_ARG_UINT("SystemInformationClass", SystemInformationClass);
    DBG_SEP(); DBG_ARG_HEX("Query", Query);
    DBG_SEP(); DBG_ARG_UINT("QueryLength", QueryLength);
    DBG_SEP(); DBG_ARG_HEX("SystemInformation", SystemInformation);
    DBG_SEP(); DBG_ARG_UINT("SystemInformationLength", SystemInformationLength);
    DBG_SEP(); DBG_ARG_HEX("ReturnLength", ReturnLength);
    DBG_END_ARGS();
    /* SystemSupportedProcessorArchitectures (181) / ...2 (230): the machine list behind
     * RtlWow64GetProcessMachines -> IsWow64Process2 -> GetNativeSystemInfo.  One native
     * machine (no WoW64), terminated by a zero entry.  msi's validate_package_platform
     * refused every x64 MSI with ERROR_INSTALL_PLATFORM_UNSUPPORTED (1633) while this
     * returned STATUS_NOT_IMPLEMENTED (native machine 0). */
    if (SystemInformationClass == 181 || SystemInformationClass == 230) {
        unsigned int *m = (unsigned int *)SystemInformation;
#if defined(__aarch64__)
        unsigned int machine = 0xAA64;
#else
        unsigned int machine = 0x8664;
#endif
        if (!Query || QueryLength < sizeof(void *)) return STATUS_INVALID_PARAMETER;
#if defined(MYOS_HAS_WOW64)
        {
            /* x86-64 also runs 32-bit programs (WoW64); "Process" marks the
             * machine of the process the handle in Query names */
            extern int myos_wow64_is_pid(ULONG pid);
            extern int ntdll_myos_resolve_process_handle(HANDLE handle, int *pid_out);
            HANDLE process = *(HANDLE *)Query;
            int pid = 0;
            if (process && !ntdll_myos_resolve_process_handle(process, &pid)) pid = 0;
            int wow = myos_wow64_is_pid(pid > 0 ? (ULONG)pid : 0);
            if (ReturnLength) *ReturnLength = 3 * sizeof(unsigned int);
            if (SystemInformationLength < 3 * sizeof(unsigned int)) return STATUS_BUFFER_TOO_SMALL;
            m[0] = machine | (1u << 16) | (1u << 17) | (1u << 18) | (wow ? 0 : (1u << 19));
            m[1] = 0x014c | (1u << 17) /* UserMode */ | (1u << 20) /* WoW64Container */ | (wow ? (1u << 19) : 0);
            m[2] = 0;
            return 0;
        }
#endif
        if (ReturnLength) *ReturnLength = 2 * sizeof(unsigned int);
        if (SystemInformationLength < 2 * sizeof(unsigned int)) return STATUS_BUFFER_TOO_SMALL;
        m[0] = machine | (1u << 16) /* KernelMode */ | (1u << 17) /* UserMode */ |
               (1u << 18) /* Native */ | (1u << 19) /* Process */;
        m[1] = 0;
        return 0;
    }
    /* SystemLogicalProcessorInformationEx (107): GetLogicalProcessorInformationEx,
     * GetMaximumProcessorGroupCount, GetActiveProcessorCount.  The same one-processor machine the
     * other classes describe (SystemBasicInformation, class 73): one group, one core, one package,
     * one NUMA node, three caches.  .NET's garbage collector refuses to start without a group
     * ("GC: Failed to initialize GCToOSInterface": GetMaximumProcessorGroupCount returned 0). */
    if (SystemInformationClass == 107) {
        extern ULONG ntdll_myos_cpu_count(void);
        extern ULONG_PTR ntdll_myos_cpu_mask(void);
        ULONG ncpu = ntdll_myos_cpu_count(), relation, total = 0, i;
        ULONG_PTR all = ntdll_myos_cpu_mask();
        unsigned char rec[80], *out = SystemInformation;
        static const struct { unsigned char level, assoc; unsigned short line; ULONG size, type; } caches[3] = {
            { 1, 8, 64, 32 * 1024, 2 /* data */ }, { 1, 8, 64, 32 * 1024, 1 /* instruction */ }, { 2, 8, 64, 1024 * 1024, 0 /* unified */ } };
        if (!Query || QueryLength < sizeof(ULONG)) return STATUS_INVALID_PARAMETER;
        relation = *(ULONG *)Query;
        for (i = 0; i < ncpu + 6; i++) {
            /* order: one core per processor (ntdll_myos_cpu_count), package, numa node, 3 caches,
             * group */
            ULONG j = i < ncpu ? 0 : i - ncpu + 1;   /* 0 core, 1 package, 2 numa, 3-5 caches, 6 group */
            ULONG rel = j == 0 ? 0 : j == 1 ? 3 : j == 2 ? 1 : j < 6 ? 2 : 4, size;
            ULONG_PTR mask = j == 0 ? (ULONG_PTR)1 << i : all;
            if (relation != 0xffff && relation != rel) continue;
            memset(rec, 0, sizeof(rec));
            if (rel == 0 || rel == 3) {          /* PROCESSOR_RELATIONSHIP */
                size = 48; *(unsigned short *)(rec + 8 + 22) = 1; *(ULONG_PTR *)(rec + 8 + 24) = mask;
            } else if (rel == 1) {               /* NUMA_NODE_RELATIONSHIP */
                size = 48; *(unsigned short *)(rec + 8 + 22) = 1; *(ULONG_PTR *)(rec + 8 + 24) = mask;
            } else if (rel == 2) {               /* CACHE_RELATIONSHIP */
                size = 56;
                rec[8] = caches[j - 3].level; rec[9] = caches[j - 3].assoc;
                *(unsigned short *)(rec + 10) = caches[j - 3].line;
                *(ULONG *)(rec + 12) = caches[j - 3].size; *(ULONG *)(rec + 16) = caches[j - 3].type;
                *(unsigned short *)(rec + 8 + 30) = 1; *(ULONG_PTR *)(rec + 8 + 32) = mask;
            } else {                             /* GROUP_RELATIONSHIP */
                size = 80;
                *(unsigned short *)(rec + 8) = 1; *(unsigned short *)(rec + 10) = 1;
                rec[8 + 24] = (unsigned char)ncpu; rec[8 + 25] = (unsigned char)ncpu;
                *(ULONG_PTR *)(rec + 8 + 24 + 40) = mask;
            }
            *(ULONG *)rec = rel; *(ULONG *)(rec + 4) = size;
            if (out && total + size <= SystemInformationLength) memcpy(out + total, rec, size);
            total += size;
        }
        if (ReturnLength) *ReturnLength = total;
        if (!total) return STATUS_INVALID_PARAMETER;
        return total <= SystemInformationLength && out ? 0 : (NTSTATUS)0xC0000004;   /* STATUS_INFO_LENGTH_MISMATCH */
    }
    (void)Query; (void)QueryLength;
    (void)SystemInformation; (void)SystemInformationLength;
    if (ReturnLength) *ReturnLength = 0;
    return STATUS_NOT_IMPLEMENTED;
}

/* NtContinueEx — extended continue (signal_x86_64.c) */
NTSTATUS __attribute__((stdcall)) NtContinueEx(void *context, void *continuation)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtContinueEx"); DBG_ARG_HEX("context", context); DBG_SEP(); DBG_ARG_HEX("continuation", continuation); DBG_END_ARGS();
    (void)continuation;
    extern NTSTATUS __attribute__((stdcall)) NtContinue(void *context, unsigned char TestAlert);
    return NtContinue(context, 0);
}

/* RtlVirtualUnwind2 — extended unwind (signal_x86_64.c) */
typedef struct _RUNTIME_FUNCTION {
    DWORD BeginAddress;
    DWORD EndAddress;
    DWORD UnwindData;
} RUNTIME_FUNCTION;

extern void * __attribute__((stdcall)) RtlVirtualUnwind(
    DWORD HandlerType, unsigned long long ImageBase, unsigned long long ControlPc,
    RUNTIME_FUNCTION *FunctionEntry, void *ContextRecord,
    void **HandlerData, unsigned long long *EstablisherFrame, void *ContextPointers);

NTSTATUS __attribute__((stdcall)) RtlVirtualUnwind2(
    DWORD HandlerType, unsigned long long ImageBase, unsigned long long ControlPc,
    RUNTIME_FUNCTION *FunctionEntry, void *ContextRecord,
    void *MachineFrameUnwound, void **HandlerData,
    unsigned long long *EstablisherFrame, void *ContextPointers,
    unsigned long long *LowLimit, unsigned long long *HighLimit,
    void *HandlerRoutine, DWORD Flags)
{
    void *handler;

    /* Keep this bridge minimal and side-effect free; it is called in the
     * middle of Wine's x64 exception path, where returning
     * STATUS_NOT_IMPLEMENTED recursively re-enters raise_status(). */
    if (MachineFrameUnwound) *(unsigned char *)MachineFrameUnwound = 0;
    if (LowLimit) *LowLimit = 0;
    if (HighLimit) *HighLimit = 0;
    if (HandlerRoutine) *(void **)HandlerRoutine = NULL;

    handler = RtlVirtualUnwind(HandlerType, ImageBase, ControlPc, FunctionEntry,
                               ContextRecord, HandlerData, EstablisherFrame,
                               ContextPointers);
    if (HandlerRoutine) *(void **)HandlerRoutine = handler;
    (void)Flags;
    return STATUS_SUCCESS;
}

/* RtlImageRvaToVa — convert RVA to virtual address (resource.c) */
typedef struct
{
    char name[8];
    DWORD virtual_size;
    DWORD virtual_address;
    DWORD size_of_raw_data;
    DWORD pointer_to_raw_data;
    DWORD pointer_to_relocations;
    DWORD pointer_to_linenumbers;
    USHORT number_of_relocations;
    USHORT number_of_linenumbers;
    DWORD characteristics;
} __attribute__((packed)) myos_image_section_header_t;

extern void * __attribute__((stdcall)) RtlImageRvaToSection(void *NtHeaders,
                                                           void *Base,
                                                           ULONG Rva);

void * __attribute__((stdcall)) RtlImageRvaToVa(
    void *NtHeaders, void *Base, DWORD Rva, void **LastRvaSection)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlImageRvaToVa");
    DBG_ARG_HEX("NtHeaders", NtHeaders);
    DBG_SEP(); DBG_ARG_HEX("Base", Base);
    DBG_SEP(); DBG_ARG_UINT("Rva", Rva);
    DBG_SEP(); DBG_ARG_HEX("LastRvaSection", LastRvaSection);
    DBG_END_ARGS();
    myos_image_section_header_t *sec;

    if (!NtHeaders || !Base) return (void *)0;

    if (LastRvaSection && *LastRvaSection)
    {
        sec = (myos_image_section_header_t *)*LastRvaSection;
        if (Rva >= sec->virtual_address &&
            Rva < sec->virtual_address + sec->size_of_raw_data)
            goto found;
    }

    sec = (myos_image_section_header_t *)RtlImageRvaToSection(NtHeaders, Base, Rva);
    if (!sec) return (void *)0;

found:
    if (LastRvaSection) *LastRvaSection = sec;
    return (char *)Base + sec->pointer_to_raw_data + (Rva - sec->virtual_address);
}

/* LdrAddRefDll — increment DLL ref count (threadpool.c) */
NTSTATUS __attribute__((stdcall)) LdrAddRefDll(ULONG Flags, void *BaseAddress)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrAddRefDll"); DBG_ARG_UINT("Flags", Flags); DBG_SEP(); DBG_ARG_HEX("BaseAddress", BaseAddress); DBG_END_ARGS();
    (void)Flags; (void)BaseAddress;
    return STATUS_SUCCESS; /* No-op — DLLs stay loaded */
}

/* LdrLockLoaderLock / LdrUnlockLoaderLock — serialise loader access (actctx.c)
 *
 * Owned by Wine loader.c once that file is built into ntdll.dll.
 */
#if 0
NTSTATUS __attribute__((stdcall)) LdrLockLoaderLock(ULONG flags, ULONG *disposition, void **cookie)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrLockLoaderLock");
    DBG_ARG_UINT("flags", flags);
    DBG_SEP(); DBG_ARG_HEX("disposition", disposition);
    DBG_SEP(); DBG_ARG_HEX("cookie", cookie);
    DBG_END_ARGS();
    (void)flags;
    RtlEnterCriticalSection(&myos_loader_lock);
    if (disposition) *disposition = 1; /* acquired */
    if (cookie) *cookie = &myos_loader_lock;
    return STATUS_SUCCESS;
}

NTSTATUS __attribute__((stdcall)) LdrUnlockLoaderLock(ULONG flags, void *cookie)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrUnlockLoaderLock"); DBG_ARG_UINT("flags", flags); DBG_SEP(); DBG_ARG_HEX("cookie", cookie); DBG_END_ARGS();
    (void)flags; (void)cookie;
    RtlLeaveCriticalSection(&myos_loader_lock);
    return STATUS_SUCCESS;
}
#endif

/* user_callback_handler — referenced by signal_x86_64.c .xdata as SEH handler */
void __attribute__((cdecl)) user_callback_handler(void) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "user_callback_handler"); DBG_END_ARGS();
    /* SEH unwind handler for KiUserCallbackDispatcher — no-op stub */
}

/* ============================================================================
 * Rtl* Path functions — needed by Wine kernelbase loader.c/path.c
 * ============================================================================ */

/* RtlGetExePath — return the executable's directory */
NTSTATUS __attribute__((stdcall)) RtlGetExePath(const WCHAR *name, WCHAR **path)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlGetExePath"); DBG_ARG_WSTR("name", name); DBG_SEP(); DBG_ARG_WSTR("path", path); DBG_END_ARGS();
    (void)name;
    /* Return "C:\" as the exe directory */
    static WCHAR exe_path[] = { 'C',':','\\',0 };
    if (path) *path = exe_path;
    return STATUS_SUCCESS;
}

/* RtlGetSearchPath — return search path */
NTSTATUS __attribute__((stdcall)) RtlGetSearchPath(WCHAR **path)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlGetSearchPath"); DBG_ARG_WSTR("path", path); DBG_END_ARGS();
    static WCHAR search_path[] = { 'C',':','\\',';','C',':','\\','W','I','N','D','O','W','S',0 };
    if (path) *path = search_path;
    return STATUS_SUCCESS;
}

/* RtlReleasePath — free a path returned by RtlGetExePath/RtlGetSearchPath */
void __attribute__((stdcall)) RtlReleasePath(WCHAR *path)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlReleasePath"); DBG_ARG_WSTR("path", path); DBG_END_ARGS();
    /* Our paths are static — nothing to free */
    (void)path;
}

/* RtlUshortByteSwap — swap bytes of a 16-bit value */
USHORT __attribute__((cdecl)) RtlUshortByteSwap(USHORT v)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlUshortByteSwap"); DBG_ARG_UINT("v", v); DBG_END_ARGS();
    return (v >> 8) | (v << 8);
}

/* RtlUlongByteSwap — swap bytes of a 32-bit value */
ULONG __attribute__((cdecl)) RtlUlongByteSwap(ULONG v)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlUlongByteSwap"); DBG_ARG_UINT("v", v); DBG_END_ARGS();
    return ((v >> 24) & 0xFF) | ((v >> 8) & 0xFF00) |
           ((v << 8) & 0xFF0000) | ((v << 24) & 0xFF000000);
}

/* RtlUlonglongByteSwap — swap bytes of a 64-bit value */
unsigned long long __attribute__((cdecl)) RtlUlonglongByteSwap(unsigned long long v)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlUlonglongByteSwap"); DBG_ARG_HEX("v", v); DBG_END_ARGS();
    return ((v >> 56) & 0xFF) | ((v >> 40) & 0xFF00) |
           ((v >> 24) & 0xFF0000) | ((v >> 8) & 0xFF000000ULL) |
           ((v << 8) & 0xFF00000000ULL) | ((v << 24) & 0xFF0000000000ULL) |
           ((v << 40) & 0xFF000000000000ULL) | ((v << 56) & 0xFF00000000000000ULL);
}

/* --- Missing globals/functions referenced by Wine PE sources --- */

/* windows_dir — used by env.c for RtlSetCurrentDirectory default */
const unsigned short windows_dir[] = { 'C',':','\\','W','I','N','D','O','W','S', 0 };

/* loader_init — called by signal_x86_64.c after thread context setup
 *
 * Owned by Wine loader.c once that file is built into ntdll.dll.
 */
#if 0
void loader_init(void *context, void **entry)
{
    void *teb = NtCurrentTeb();
    void *peb;
    HANDLE heap;

    (void)context;
    (void)entry;

    if (!teb) return;
    peb = *(void **)((char *)teb + 0x60);
    if (!peb) return;

    if (!myos_loader_init_done)
    {
        RtlInitializeBitMap(&myos_tls_bitmap, (ULONG *)((char *)peb + 0x80), 64);
        RtlInitializeBitMap(&myos_tls_expansion_bitmap, (ULONG *)((char *)peb + 0x240), 32 * 32);
        RtlSetBits(&myos_tls_bitmap, 0, 1);
        myos_loader_init_done = 1;
    }

    *(void **)((char *)peb + 0x38) = &myos_peb_lock;                 /* FastPebLock */
    *(void **)((char *)peb + 0x110) = &myos_loader_lock;             /* LoaderLock */
    *(void **)((char *)peb + 0x78) = &myos_tls_bitmap;               /* TlsBitmap */
    *(void **)((char *)peb + 0x238) = &myos_tls_expansion_bitmap;    /* TlsExpansionBitmap */

    heap = *(HANDLE *)((char *)peb + 0x30);                          /* ProcessHeap */
    if (!heap || heap == (HANDLE)(uintptr_t)0x16000 || heap == (HANDLE)(uintptr_t)0x6000)   /* kernel sentinel (PE_HEAP_VA) */
    {
        heap = RtlCreateHeap(0, NULL, 0, 0, NULL, NULL);
        if (heap) *(HANDLE *)((char *)peb + 0x30) = heap;
    }

    myos_process_heaps[0] = *(HANDLE *)((char *)peb + 0x30);
    *(ULONG *)((char *)peb + 0xe8) = 1;                              /* NumberOfHeaps */
    *(ULONG *)((char *)peb + 0xec) = 1;                              /* MaximumNumberOfHeaps */
    *(void **)((char *)peb + 0xf0) = myos_process_heaps;             /* ProcessHeaps */

    DbgPrint("[WINE-LDR] loader_init: teb=%p peb=%p heap=%p ldr=%p params=%p\n",
             teb, peb, *(void **)((char *)peb + 0x30),
             *(void **)((char *)peb + 0x18), *(void **)((char *)peb + 0x20));
}
#endif
