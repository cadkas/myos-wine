/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* dxghost.c - D3DKMT calls of a Windows program forwarded to MyOS' dxgkrnl in the driver host (myosdxg.sys), when a
 * full WDDM driver runs there (GPU.CFG wddm=1 + windrv on).  One device control on \Device\DxgKrnl per call
 * (wine/myosdxg/kmt_proto.h).  The hooks sit at the top of win32u's own NtGdiDdDDI* functions (d3dkmt.c, sysparams.c,
 * marked "MyOS:"); a program without such an adapter keeps Wine's behaviour.
 *
 * Stage M1/M2: adapter enumeration, open / close, QueryAdapterInfo, Escape, CreateDevice / DestroyDevice.
 * Stage M3: paging queues, monitored fence sync objects, allocations + shared-section Lock2/Unlock2,
 *           per-process GPU virtual address space (Reserve/Free/Map/Update), MakeResident/Evict, CreateContextVirtual. */
#include <stdarg.h>
#include <string.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "wingdi.h"
#include <stdio.h>
#include "ddk/d3dkmthk.h"
#include "../myosdxg/kmt_proto.h"
#include "../ntdll_myos/ntdll_myos_handles.h"   /* myos_nth_section_id: the kernel mapping behind a section handle */

__declspec(dllimport) void myos_print(const char *s);

static inline void *dxg_heap_alloc(size_t size)
{
    return RtlAllocateHeap(NtCurrentTeb()->Peb->ProcessHeap, 0, size);
}
static inline void dxg_heap_free(void *p)
{
    if (p) RtlFreeHeap(NtCurrentTeb()->Peb->ProcessHeap, 0, p);
}

extern HDC WINAPI NtUserGetDC( HWND hwnd );
extern INT WINAPI NtUserReleaseDC( HWND hwnd, HDC hdc );
#include "present_place.h"
__declspec(dllimport) int  myos_thread_create(void (*entry)(void *), void *arg, unsigned int stack_size);
__declspec(dllimport) void myos_thread_exit(void);
extern INT WINAPI NtGdiStretchDIBitsInternal( HDC hdc, INT x_dst, INT y_dst, INT width_dst, INT height_dst,
                                              INT x_src, INT y_src, INT width_src, INT height_src,
                                              const void *bits, const BITMAPINFO *bmi, UINT coloruse,
                                              DWORD rop, UINT max_info, UINT max_bits, HANDLE xform );
extern int get_system_metrics( int index );

static HANDLE dxg_dev;
static int dxg_state;                         /* 0 unknown, 1 present, 2 absent */
static int dxg_wow64_cached = -1;
static kmt_rep_t dxg_info;

static int dxg_is_wow64(void)
{
    if (dxg_wow64_cached < 0) {
        ULONG_PTR wow = 0;
        dxg_wow64_cached = (!NtQueryInformationProcess((HANDLE)(LONG_PTR)-1, ProcessWow64Information,
                                                       &wow, sizeof(wow), NULL) && wow != 0) ? 1 : 0;
    }
    return dxg_wow64_cached;
}

static inline ULONG_PTR dxg_map_zero_bits(void)
{
    return dxg_is_wow64() ? (ULONG_PTR)0x7FFFFFFFu : 0;
}

static void dxg_log(const char *s) { myos_print(s); }

static inline int dxg_is_dev(UINT h)   { return (h & KMT_HANDLE_MASK) == KMT_DEV_BASE; }
/* devices that are lost: their work has stopped the GPU (myosdxg: kmt_lose); D3DKMTGetDeviceState tells the program's driver */
#define DXG_DEVICE_LOST ((NTSTATUS)0xC01E0200)
static UINT dxg_lost[32]; static LONG dxg_nlost;
static int dxg_dev_lost(UINT hdev) { for (LONG i = 0; i < dxg_nlost && i < 32; i++) if (dxg_lost[i] == hdev) return 1; return 0; }
static inline int dxg_is_pq(UINT h)    { return (h & KMT_HANDLE_MASK) == KMT_PQ_BASE; }
static inline int dxg_is_sync(UINT h)  { return (h & KMT_HANDLE_MASK) == KMT_SYNC_BASE; }
static inline int dxg_is_ctx(UINT h)   { return (h & KMT_HANDLE_MASK) == KMT_CTX_BASE; }
static inline int dxg_is_res(UINT h)   { return (h & KMT_HANDLE_MASK) == KMT_RES_BASE; }
static inline int dxg_is_alloc(UINT h) { return (h & KMT_HANDLE_MASK) == KMT_ALLOC_BASE; }

static inline void dxg_cpu_pause(void)
{
#if defined(__x86_64__) || defined(__i386__)
    __asm__ __volatile__("pause");
#elif defined(__aarch64__)
    __asm__ __volatile__("yield");
#endif
}

static NTSTATUS dxg_call_ex(const void *rq, ULONG rq_len, void *rp, ULONG rp_len)
{
    IO_STATUS_BLOCK io;
    NTSTATUS st;
    if (!dxg_dev) {
        UNICODE_STRING name;
        OBJECT_ATTRIBUTES oa;
        static const WCHAR devname[] = {'\\','D','e','v','i','c','e','\\','D','x','g','K','r','n','l',0};
        HANDLE h;
        name.Buffer = (WCHAR *)devname; name.Length = sizeof(devname) - sizeof(WCHAR); name.MaximumLength = sizeof(devname);
        InitializeObjectAttributes(&oa, &name, OBJ_CASE_INSENSITIVE, NULL, NULL);
        st = NtCreateFile(&h, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                          FILE_OPEN, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0);
        if (st) return st;
        if (InterlockedCompareExchangePointer(&dxg_dev, h, NULL)) NtClose(h);
    }
    st = NtDeviceIoControlFile(dxg_dev, NULL, NULL, NULL, &io, MYOS_KMT_IOCTL, (void *)rq, rq_len, rp, rp_len);
    if (st) return st;
    if (io.Information < KMT_REP_HEAD) return STATUS_DEVICE_PROTOCOL_ERROR;
    return (NTSTATUS)((const kmt_rep_t *)rp)->status;
}

static NTSTATUS dxg_call(kmt_req_t *rq, kmt_rep_t *rp)
{
    return dxg_call_ex(rq, KMT_REQ_HEAD + rq->size, rp, sizeof(*rp));
}

/* Driver-private data larger than one host request: into a staging buffer of the host in pieces, the call
   itself with the buffer's token, the answer back in pieces.  op = KMT_OP_QUERY_ADAPTER_INFO_BIG (token in
   handle) or KMT_OP_ESCAPE_BIG (device / context in handle / handle2, token as data). */
static NTSTATUS dxg_big_call(unsigned op, unsigned type, unsigned long long h, unsigned long long h2,
                             void *data, unsigned size, int out_always)
{
    kmt_req_t *rq = dxg_heap_alloc(sizeof(*rq));
    kmt_rep_t *rp = dxg_heap_alloc(sizeof(*rp));
    unsigned long long token = 0;
    unsigned off, n;
    NTSTATUS st = STATUS_NO_MEMORY, st2;
    if (!rq || !rp) goto out;
    memset(rq, 0, KMT_REQ_HEAD);
    rq->op = KMT_OP_BIG_BEGIN; rq->type = size;
    if ((st = dxg_call(rq, rp))) goto out;
    token = rp->u.raw[0];
    for (off = 0; off < size && !st; off += n) {
        n = size - off > MYOS_KMT_DATA_MAX ? MYOS_KMT_DATA_MAX : size - off;
        memset(rq, 0, KMT_REQ_HEAD);
        rq->op = KMT_OP_BIG_PUT; rq->handle = token; rq->handle2 = off; rq->size = n;
        memcpy(rq->data, (const char *)data + off, n);
        st = dxg_call(rq, rp);
    }
    if (!st) {
        memset(rq, 0, KMT_REQ_HEAD);
        rq->op = op; rq->type = type;
        if (op == KMT_OP_ESCAPE_BIG) {
            rq->handle = h; rq->handle2 = h2; rq->size = sizeof(token);
            memcpy(rq->data, &token, sizeof(token));
        } else rq->handle = token;
        st = dxg_call(rq, rp);
        if (!st || out_always) {
            for (off = 0; off < size; off += n) {
                n = size - off > MYOS_KMT_DATA_MAX ? MYOS_KMT_DATA_MAX : size - off;
                memset(rq, 0, KMT_REQ_HEAD);
                rq->op = KMT_OP_BIG_GET; rq->handle = token; rq->handle2 = off; rq->type = n;
                st2 = dxg_call(rq, rp);
                if (st2 || rp->size != n) { if (!st) st = st2 ? st2 : STATUS_DEVICE_PROTOCOL_ERROR; break; }
                memcpy((char *)data + off, rp->data, n);
            }
        }
    }
    memset(rq, 0, KMT_REQ_HEAD);
    rq->op = KMT_OP_BIG_END; rq->handle = token;
    dxg_call(rq, rp);
out:
    if (rq) dxg_heap_free(rq);
    if (rp) dxg_heap_free(rp);
    return st;
}

/* A request whose driver-private data does not fit into one host request is refused - never silently: a
   driver that gets no answer to such a query usually just reports "not supported" much later. */
static void dxg_too_big(const char *what, unsigned type, unsigned size)
{
    static int logged;
    char line[160];
    if (logged++ >= 16) return;
    _snprintf(line, sizeof(line), "[DXGHOST] %s type %u with %u bytes of driver data refused: more than the %u a host request carries\n",
              what, type, size, (unsigned)MYOS_KMT_DATA_MAX);
    dxg_log(line);
}

/* is there a full WDDM adapter in the driver host (asked once per process) */
static int dxg_present(void)
{
    if (!dxg_state) {
        kmt_req_t *rq = dxg_heap_alloc(sizeof(*rq));
        NTSTATUS st = STATUS_NO_MEMORY;
        if (rq) {
            memset(rq, 0, KMT_REQ_HEAD);
            rq->op = KMT_OP_ADAPTER;
            st = dxg_call(rq, &dxg_info);
            dxg_heap_free(rq);
        }
        dxg_state = !st && dxg_info.u.adapter.full ? 1 : 2;
        if (dxg_state == 1) dxg_log("[DXGHOST] a full WDDM adapter in the driver host: D3DKMT goes there\n");
        else {
            char line[96];
            _snprintf(line, sizeof(line), "[DXGHOST] no driver-host adapter (0x%08x, full %u)\n", (unsigned)st, dxg_info.u.adapter.full);
            dxg_log(line);
        }
    }
    return dxg_state == 1;
}

/* the driver host adapter's LUID into *luid when there is one (the display's adapter is that one then) */
int myos_dxg_adapter_luid(LUID *luid)
{
    if (!luid || !dxg_present()) return 0;
    luid->LowPart = dxg_info.u.adapter.luid_low; luid->HighPart = dxg_info.u.adapter.luid_high;
    return 1;
}

/* the driver host adapter's PCI IDs when myosdxg.sys drives the display (even before/without full 3D clients) */
int myos_dxg_adapter_pci(unsigned int *vendor, unsigned int *device, unsigned int *subsys, unsigned int *revision)
{
    dxg_present();
    if (!dxg_info.u.adapter.vendor || !dxg_info.u.adapter.device) return 0;
    if (vendor) *vendor = dxg_info.u.adapter.vendor;
    if (device) *device = dxg_info.u.adapter.device;
    if (subsys) *subsys = dxg_info.u.adapter.subsys;
    if (revision) *revision = dxg_info.u.adapter.revision;
    return 1;
}

/* the same, but only when this process already knows the host's adapter: never asks the host (it is called
   from the display configuration code, with its lock held, in every process) */
int myos_dxg_adapter_luid_known(LUID *luid)
{
    if (!luid || dxg_state != 1) return 0;
    luid->LowPart = dxg_info.u.adapter.luid_low; luid->HighPart = dxg_info.u.adapter.luid_high;
    return 1;
}

int myos_dxg_enum_adapters2(D3DKMT_ENUMADAPTERS2 *desc, NTSTATUS *status)
{
    if (!desc || !dxg_present()) return 0;
    if (!desc->pAdapters) { desc->NumAdapters = 1; *status = STATUS_SUCCESS; return 1; }
    if (desc->NumAdapters < 1) { desc->NumAdapters = 1; *status = STATUS_BUFFER_TOO_SMALL; return 1; }
    memset(&desc->pAdapters[0], 0, sizeof(desc->pAdapters[0]));
    desc->pAdapters[0].hAdapter = DXG_ADAPTER_HANDLE;
    desc->pAdapters[0].AdapterLuid.LowPart = dxg_info.u.adapter.luid_low;
    desc->pAdapters[0].AdapterLuid.HighPart = dxg_info.u.adapter.luid_high;
    desc->pAdapters[0].NumOfSources = dxg_info.u.adapter.sources;
    desc->NumAdapters = 1;
    *status = STATUS_SUCCESS;
    {
        static int logged;
        if (logged++ < 12) dxg_log("[DXGHOST] EnumAdapters2: our adapter\n");
    }
    return 1;
}

int myos_dxg_open_adapter_from_luid(D3DKMT_OPENADAPTERFROMLUID *desc, NTSTATUS *status)
{
    if (!desc || !dxg_present()) return 0;
    if (desc->AdapterLuid.LowPart != dxg_info.u.adapter.luid_low || desc->AdapterLuid.HighPart != dxg_info.u.adapter.luid_high) return 0;
    desc->hAdapter = DXG_ADAPTER_HANDLE;
    *status = STATUS_SUCCESS;
    {
        static int logged;
        if (logged++ < 12) dxg_log("[DXGHOST] OpenAdapterFromLuid: our adapter\n");
    }
    return 1;
}

int myos_dxg_open_adapter_from_hdc(D3DKMT_OPENADAPTERFROMHDC *desc, NTSTATUS *status)
{
    if (!desc || !dxg_present()) return 0;
    desc->hAdapter = DXG_ADAPTER_HANDLE;
    desc->AdapterLuid.LowPart = dxg_info.u.adapter.luid_low;
    desc->AdapterLuid.HighPart = dxg_info.u.adapter.luid_high;
    desc->VidPnSourceId = 0;
    *status = STATUS_SUCCESS;
    return 1;
}

int myos_dxg_open_adapter_from_device_name(D3DKMT_OPENADAPTERFROMDEVICENAME *desc, NTSTATUS *status)
{
    char needle[32], up[256];
    size_t i, nlen;
    if (!desc || !desc->pDeviceName || !dxg_present()) return 0;
    if (!dxg_info.u.adapter.vendor || !dxg_info.u.adapter.device) return 0;
    _snprintf(needle, sizeof(needle), "VEN_%04X&DEV_%04X", dxg_info.u.adapter.vendor, dxg_info.u.adapter.device);
    nlen = strlen(needle);
    for (i = 0; i + 1 < sizeof(up) && desc->pDeviceName[i]; i++) {
        WCHAR ch = desc->pDeviceName[i];
        if (ch >= 'a' && ch <= 'z') ch -= 32;
        up[i] = (ch < 128) ? (char)ch : '?';
    }
    up[i] = 0;
    if (!strstr(up, needle) && nlen) return 0;
    desc->hAdapter = DXG_ADAPTER_HANDLE;
    desc->AdapterLuid.LowPart = dxg_info.u.adapter.luid_low;
    desc->AdapterLuid.HighPart = dxg_info.u.adapter.luid_high;
    *status = STATUS_SUCCESS;
    {
        static int logged;
        if (logged++ < 12) dxg_log("[DXGHOST] OpenAdapterFromDeviceName: our adapter\n");
    }
    return 1;
}

int myos_dxg_close_adapter(D3DKMT_HANDLE adapter, NTSTATUS *status)
{
    if (adapter != DXG_ADAPTER_HANDLE) return 0;
    *status = STATUS_SUCCESS;
    return 1;
}

int myos_dxg_query_adapter_info(D3DKMT_QUERYADAPTERINFO *desc, NTSTATUS *status)
{
    kmt_req_t *rq;
    kmt_rep_t *rp;
    if (!desc || desc->hAdapter != DXG_ADAPTER_HANDLE) return 0;
    if (desc->PrivateDriverDataSize > MYOS_KMT_DATA_MAX) {
        if (desc->Type == 0 /* KMTQAITYPE_UMDRIVERPRIVATE */ && desc->pPrivateDriverData &&
            desc->PrivateDriverDataSize <= MYOS_KMT_BIG_MAX) {
            static int logged;
            *status = dxg_big_call(KMT_OP_QUERY_ADAPTER_INFO_BIG, 0, 0, 0, desc->pPrivateDriverData,
                                   desc->PrivateDriverDataSize, 0);
            if (logged++ < 20) {
                char line[112];
                _snprintf(line, sizeof(line), "[DXGHOST] QueryAdapterInfo type 0 (%u bytes, in pieces): 0x%08x%c",
                          desc->PrivateDriverDataSize, (unsigned)*status, 10);
                dxg_log(line);
            }
            return 1;
        }
        dxg_too_big("QueryAdapterInfo", desc->Type, desc->PrivateDriverDataSize);
        *status = STATUS_INVALID_PARAMETER; return 1;
    }
    rq = dxg_heap_alloc(sizeof(*rq)); rp = dxg_heap_alloc(sizeof(*rp));
    if (!rq || !rp) { if (rq) dxg_heap_free(rq); if (rp) dxg_heap_free(rp); *status = STATUS_NO_MEMORY; return 1; }
    memset(rq, 0, KMT_REQ_HEAD);
    rq->op = KMT_OP_QUERY_ADAPTER_INFO; rq->type = desc->Type; rq->size = desc->PrivateDriverDataSize;
    rq->flags = dxg_is_wow64() ? KMT_QAI_WOW64_BIT : 0;
    if (desc->pPrivateDriverData) memcpy(rq->data, desc->pPrivateDriverData, rq->size);
    *status = dxg_call(rq, rp);
    if (!*status && desc->pPrivateDriverData) memcpy(desc->pPrivateDriverData, rp->data, rp->size < desc->PrivateDriverDataSize ? rp->size : desc->PrivateDriverDataSize);
    {
        static int logged;
        if (desc->Type != 48 && logged++ < 200) {          /* QUERYREGISTRY (48) is the loader's, many and dull */
            char line[96];
            _snprintf(line, sizeof(line), "[DXGHOST] QueryAdapterInfo type %u (%u bytes): 0x%08x\n", desc->Type, desc->PrivateDriverDataSize, (unsigned)*status);
            dxg_log(line);
        }
    }
    dxg_heap_free(rq); dxg_heap_free(rp);
    return 1;
}

int myos_dxg_query_video_memory_info(D3DKMT_QUERYVIDEOMEMORYINFO *desc, NTSTATUS *status)
{
    if (!desc || desc->hAdapter != DXG_ADAPTER_HANDLE) return 0;
    desc->Budget = 2048ULL << 20;
    desc->CurrentUsage = 0;
    desc->CurrentReservation = 0;
    desc->AvailableForReservation = 1024ULL << 20;
    *status = STATUS_SUCCESS;
    return 1;
}

/* Nvidia WDDM RM-control escapes (signature "NVDA", id 0x0500002b) can carry an embedded user-space pointer
 * inside their inline params struct at +0x44. Because myosdxg.sys runs in winedevice.exe's address space,
 * marshal the referenced user buffer across the escape IOCTL so nvlddmkm's osCopyIn/osCopyOut succeed. */
static int dxg_nv_esc_aux(const void *buf, UINT len, UINT *out_ptr_off, UINT *out_aux_len, UINT64 *out_uptr)
{
    const UINT *w = (const UINT *)buf;
    UINT cmd, psz, ptr_off = 0, aux_len = 0;
    UINT64 uptr = 0;
    if (!buf || len < 0x54 || w[0] != 0x4e564441u || w[4] != 0x0500002bu) return 0;
    cmd = w[14]; psz = w[15];
    if (cmd == 0x2080a040u && psz == 0x28 && len >= 0x6c) {
        ptr_off = 0x4c; aux_len = w[17] * 16u;
    } else if (cmd == 0x00801b01u && psz == 0x10 && len >= 0x54) {
        ptr_off = 0x4c; aux_len = w[17];
    } else {
        return 0;
    }
    if (!aux_len || aux_len > 2048u || ptr_off + 8u > len) return 0;
    memcpy(&uptr, (const char *)buf + ptr_off, 8);
    if (!uptr || len + sizeof(kmt_esc_aux_t) + aux_len > MYOS_KMT_DATA_MAX) return 0;
    *out_ptr_off = ptr_off; *out_aux_len = aux_len; *out_uptr = uptr;
    return 1;
}

int myos_dxg_escape(const D3DKMT_ESCAPE *desc, NTSTATUS *status)
{
    kmt_req_t *rq;
    kmt_rep_t *rp;
    UINT aux_poff = 0, aux_len = 0;
    UINT64 aux_uptr = 0;
    int has_aux = 0;
    if (!desc || desc->hAdapter != DXG_ADAPTER_HANDLE) return 0;
    if (desc->PrivateDriverDataSize > MYOS_KMT_DATA_MAX) {
        if (desc->pPrivateDriverData && desc->PrivateDriverDataSize <= MYOS_KMT_BIG_MAX) {
            *status = dxg_big_call(KMT_OP_ESCAPE_BIG, desc->Flags.Value, desc->hDevice, desc->hContext,
                                   desc->pPrivateDriverData, desc->PrivateDriverDataSize, 1);
            return 1;
        }
        dxg_too_big("Escape", desc->Flags.Value, desc->PrivateDriverDataSize);
        *status = STATUS_INVALID_PARAMETER; return 1;
    }
    if (desc->pPrivateDriverData)
        has_aux = dxg_nv_esc_aux(desc->pPrivateDriverData, desc->PrivateDriverDataSize, &aux_poff, &aux_len, &aux_uptr);
    rq = dxg_heap_alloc(sizeof(*rq)); rp = dxg_heap_alloc(sizeof(*rp));
    if (!rq || !rp) { if (rq) dxg_heap_free(rq); if (rp) dxg_heap_free(rp); *status = STATUS_NO_MEMORY; return 1; }
    memset(rq, 0, KMT_REQ_HEAD);
    rq->op = KMT_OP_ESCAPE; rq->type = desc->Flags.Value;
    rq->handle = desc->hDevice; rq->handle2 = desc->hContext;
    if (has_aux) {
        kmt_esc_aux_t ax = { desc->PrivateDriverDataSize, aux_poff, aux_len, 0 };
        rq->flags = KMT_ESC_AUX_BIT;
        rq->size = (UINT)sizeof(ax) + desc->PrivateDriverDataSize + aux_len;
        memcpy(rq->data, &ax, sizeof(ax));
        memcpy(rq->data + sizeof(ax), desc->pPrivateDriverData, desc->PrivateDriverDataSize);
        memcpy(rq->data + sizeof(ax) + desc->PrivateDriverDataSize, (const void *)(ULONG_PTR)aux_uptr, aux_len);
        *status = dxg_call(rq, rp);
        if (rp->size >= sizeof(ax) + desc->PrivateDriverDataSize + aux_len) {
            memcpy(desc->pPrivateDriverData, rp->data + sizeof(ax), desc->PrivateDriverDataSize);
            memcpy((void *)(ULONG_PTR)aux_uptr, rp->data + sizeof(ax) + desc->PrivateDriverDataSize, aux_len);
        }
    } else {
        rq->size = desc->PrivateDriverDataSize;
        if (desc->pPrivateDriverData) memcpy(rq->data, desc->pPrivateDriverData, rq->size);
        *status = dxg_call(rq, rp);
        if (desc->pPrivateDriverData && rp->size) memcpy(desc->pPrivateDriverData, rp->data, rp->size < desc->PrivateDriverDataSize ? rp->size : desc->PrivateDriverDataSize);
    }
    dxg_heap_free(rq); dxg_heap_free(rp);
    return 1;
}

/* ---- M2: devices ---- */
static NTSTATUS dxg_simple(unsigned op, unsigned type, unsigned long long h, unsigned long long *out)
{
    unsigned char rq_buf[KMT_REQ_HEAD];
    unsigned char rp_buf[KMT_REP_HEAD];
    kmt_req_t *rq = (kmt_req_t *)rq_buf;
    kmt_rep_t *rp = (kmt_rep_t *)rp_buf;
    NTSTATUS st;
    memset(rq_buf, 0, sizeof(rq_buf));
    rq->op = op; rq->type = type; rq->handle = h;
    st = dxg_call_ex(rq_buf, KMT_REQ_HEAD, rp_buf, KMT_REP_HEAD);
    if (!st && out) *out = rp->u.raw[0];
    return st;
}

int myos_dxg_create_device(D3DKMT_CREATEDEVICE *desc, NTSTATUS *status)
{
    unsigned long long dev = 0;
    if (!desc || desc->hAdapter != DXG_ADAPTER_HANDLE) return 0;
    *status = dxg_simple(KMT_OP_CREATE_DEVICE, *(UINT *)&desc->Flags, (ULONG_PTR)NtCurrentTeb()->ClientId.UniqueProcess, &dev);
    if (!*status) {
        desc->hDevice = (D3DKMT_HANDLE)dev;
        for (int i = 0; i < 32; i++) if (dxg_lost[i] == (UINT)dev) dxg_lost[i] = 0;          /* the number is in use again */
    }
    {
        static int logged;
        if (*status || logged++ < 20) {
            char line[96];
            _snprintf(line, sizeof(line), "[DXGHOST] CreateDevice: 0x%08x, device 0x%x\n", (unsigned)*status, (unsigned)dev);
            dxg_log(line);
        }
    }
    return 1;
}

/* ---- M3: dynamically growable client-side tables (no small compile-time cap) ---- */
static volatile LONG dxg_tbl_lock_word;
static inline void dxg_tbl_lock(void)
{
    while (InterlockedCompareExchange(&dxg_tbl_lock_word, 1, 0) != 0) {
        for (int sp = 0; sp < 256; sp++) {
            if (!dxg_tbl_lock_word) break;
            dxg_cpu_pause();
        }
        if (dxg_tbl_lock_word) {
            LARGE_INTEGER d;
            d.QuadPart = -10000;
            NtDelayExecution(FALSE, &d);
        }
    }
}
static inline void dxg_tbl_unlock(void)
{
    InterlockedExchange(&dxg_tbl_lock_word, 0);
}

static int dxg_grow_table(void **ptr, UINT *cap, size_t elem_sz, UINT min_cap)
{
    UINT ncap = *cap ? *cap * 2u : (min_cap ? min_cap : 64u);
    void *nb;
    while (ncap < min_cap) ncap *= 2u;
    if (ncap > KMT_HANDLE_IDX_MASK) ncap = KMT_HANDLE_IDX_MASK;
    if (ncap <= *cap) return 0;
    nb = dxg_heap_alloc((unsigned int)((size_t)ncap * elem_sz));
    if (!nb) return 0;
    memset(nb, 0, (size_t)ncap * elem_sz);
    if (*ptr && *cap) {
        memcpy(nb, *ptr, (size_t)(*cap) * elem_sz);
        dxg_heap_free(*ptr);
    }
    *ptr = nb;
    *cap = ncap;
    return 1;
}

#define DXG_MAX_NODES 32
static volatile UINT64 dxg_fence_fallback[KMT_FENCE_NODE_BASE_QW + DXG_MAX_NODES];
static volatile UINT64 *dxg_fence_vals = dxg_fence_fallback;
static volatile UINT64 **dxg_extra_fence_chunks;
static UINT dxg_extra_fence_chunks_cap;
static UINT64 dxg_fence_gpu_base = 0x00007F0000000000ULL;
static int dxg_fence_page_tried;
static HANDLE dxg_fence_sec;
typedef struct { int used; UINT hDevice; UINT type; UINT last_node; UINT last_kmt_fence; HANDLE cpu_event; } dxg_sync_t;
typedef struct { int used; UINT hDevice; UINT sync_idx; } dxg_pq_t;
static dxg_sync_t *dxg_syncs;          static UINT dxg_syncs_cap;
static dxg_pq_t *dxg_pqs;              static UINT dxg_pqs_cap;
static UINT *dxg_ctx_node;             static UINT dxg_ctx_node_cap;       /* node | device index << 8 */
/* GPU waits of a context (WaitForSynchronizationObjectFromGpu): Windows lets the CPU go on and holds the context's
   later work until the fence value is reached.  Kept here per context and waited for at its next submission. */
#define DXG_CTX_WAITS 16
typedef struct { UINT n; struct { UINT s; UINT64 v; } w[DXG_CTX_WAITS]; } dxg_ctx_wait_t;
static dxg_ctx_wait_t *dxg_ctx_waits; static UINT dxg_ctx_waits_cap;
static UINT dxg_last_node_fence[DXG_MAX_NODES];
static UINT dxg_last_submit_node;

static volatile UINT64 *dxg_sync_val_ptr(UINT s)
{
    if (s < KMT_FENCE_SLOTS) return &dxg_fence_vals[s * KMT_FENCE_STRIDE_QW];
    UINT ch = (s - KMT_FENCE_SLOTS) >> 8;
    UINT off = (s - KMT_FENCE_SLOTS) & 255u;
    if (ch >= dxg_extra_fence_chunks_cap) {
        if (!dxg_grow_table((void **)&dxg_extra_fence_chunks, &dxg_extra_fence_chunks_cap, sizeof(volatile UINT64 *), ch + 1u))
            return &dxg_fence_fallback[0];
    }
    if (!dxg_extra_fence_chunks[ch]) {
        if (dxg_is_wow64()) {
            void *base = NULL;
            SIZE_T sz = 4096;
            if (NtAllocateVirtualMemory((HANDLE)(LONG_PTR)-1, &base, 0x7FFFFFFFu, &sz,
                                        MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE) || !base)
                return &dxg_fence_fallback[0];
            dxg_extra_fence_chunks[ch] = (volatile UINT64 *)base;
        } else {
            dxg_extra_fence_chunks[ch] = dxg_heap_alloc(256 * sizeof(UINT64));
            if (!dxg_extra_fence_chunks[ch]) return &dxg_fence_fallback[0];
        }
        memset((void *)dxg_extra_fence_chunks[ch], 0, 256 * sizeof(UINT64));
    }
    return &dxg_extra_fence_chunks[ch][off];
}

static inline void dxg_ctx_set_node(UINT hctx, UINT node, UINT hdev)
{
    if (!dxg_is_ctx(hctx)) return;
    UINT idx = hctx - KMT_CTX_BASE;
    dxg_tbl_lock();
    if (idx >= dxg_ctx_node_cap && !dxg_grow_table((void **)&dxg_ctx_node, &dxg_ctx_node_cap, sizeof(UINT), idx + 1u)) {
        dxg_tbl_unlock();
        return;
    }
    dxg_ctx_node[idx] = (node < DXG_MAX_NODES ? node : 0) | (hdev & 0xffffu) << 8;
    dxg_tbl_unlock();
}

static inline UINT dxg_ctx_get_node(UINT hctx, UINT defval)
{
    UINT ret;
    if (!dxg_is_ctx(hctx)) return defval;
    UINT idx = hctx - KMT_CTX_BASE;
    dxg_tbl_lock();
    ret = idx < dxg_ctx_node_cap ? dxg_ctx_node[idx] & 0xffu : defval;
    dxg_tbl_unlock();
    return ret;
}
/* a submission was refused for good */
static void dxg_ctx_lost(UINT hctx)
{
    UINT idx = hctx - KMT_CTX_BASE, hdev = 0;
    dxg_tbl_lock();
    if (dxg_is_ctx(hctx) && idx < dxg_ctx_node_cap) hdev = KMT_DEV_BASE + (dxg_ctx_node[idx] >> 8);
    if (hdev && !dxg_dev_lost(hdev)) dxg_lost[(ULONG)InterlockedIncrement(&dxg_nlost) - 1 & 31] = hdev;
    dxg_tbl_unlock();
}

static inline int dxg_node_fence_done(UINT node, UINT kmt_fence)
{
    if (!kmt_fence || node >= DXG_MAX_NODES) return 1;
    if (!dxg_fence_sec) return 1;
    return (INT)((UINT)dxg_fence_vals[KMT_FENCE_NODE_BASE_QW + node] - kmt_fence) >= 0;
}

static NTSTATUS dxg_poll_kmt_fence(UINT node, UINT kmt_fence)
{
    unsigned char rq_buf[KMT_REQ_HEAD];
    unsigned char rp_buf[KMT_REP_HEAD];
    kmt_req_t *rq = (kmt_req_t *)rq_buf;
    memset(rq_buf, 0, sizeof(rq_buf));
    rq->op = KMT_OP_WAIT_FENCE;
    rq->type = node;
    rq->handle = kmt_fence;
    rq->flags = KMT_WAIT_POLL_BIT;
    return dxg_call_ex(rq_buf, KMT_REQ_HEAD, rp_buf, KMT_REP_HEAD);
}

static NTSTATUS dxg_wait_kmt_fence(UINT node, UINT kmt_fence)
{
    unsigned char rq_buf[KMT_REQ_HEAD];
    unsigned char rp_buf[KMT_REP_HEAD];
    kmt_req_t *rq = (kmt_req_t *)rq_buf;
    if (dxg_fence_sec && kmt_fence && node < DXG_MAX_NODES) {
        if (dxg_node_fence_done(node, kmt_fence)) return STATUS_SUCCESS;
        for (int sp = 0; sp < 4000; sp++) {
            if (dxg_node_fence_done(node, kmt_fence)) return STATUS_SUCCESS;
            dxg_cpu_pause();
        }
        /* Wait in the calling client thread so winedevice.exe's single IRP thread stays free
           for other threads submitting GPU work that may release a semaphore this batch awaits. */
        for (int ms = 0; ms < 1500; ms++) {
            if (dxg_node_fence_done(node, kmt_fence)) return STATUS_SUCCESS;
            if ((ms & 7) == 0) {
                dxg_poll_kmt_fence(node, kmt_fence);
                if (dxg_node_fence_done(node, kmt_fence)) return STATUS_SUCCESS;
            }
            {
                LARGE_INTEGER d;
                d.QuadPart = -10000; /* 1 ms */
                NtDelayExecution(FALSE, &d);
            }
        }
    }
    memset(rq_buf, 0, sizeof(rq_buf));
    rq->op = KMT_OP_WAIT_FENCE;
    rq->type = node;
    rq->handle = kmt_fence;
    return dxg_call_ex(rq_buf, KMT_REQ_HEAD, rp_buf, KMT_REP_HEAD);
}

static void dxg_ctx_wait_add(UINT hctx, UINT s, UINT64 v)
{
    UINT idx, i;
    if (!dxg_is_ctx(hctx)) return;
    idx = hctx - KMT_CTX_BASE;
    dxg_tbl_lock();
    if (idx >= dxg_ctx_waits_cap && !dxg_grow_table((void **)&dxg_ctx_waits, &dxg_ctx_waits_cap, sizeof(dxg_ctx_wait_t), idx + 1u)) {
        dxg_tbl_unlock();
        return;
    }
    for (i = 0; i < dxg_ctx_waits[idx].n; i++)
        if (dxg_ctx_waits[idx].w[i].s == s) { if (v > dxg_ctx_waits[idx].w[i].v) dxg_ctx_waits[idx].w[i].v = v; break; }
    if (i == dxg_ctx_waits[idx].n && i < DXG_CTX_WAITS) {
        dxg_ctx_waits[idx].w[i].s = s; dxg_ctx_waits[idx].w[i].v = v;
        dxg_ctx_waits[idx].n++;
    }
    dxg_tbl_unlock();
}

/* before a context's submission: every fence value it was told to wait for (at most 1 s each - a value only a later
   CPU signal of this very thread would reach must not block the program for good) */
static void dxg_ctx_wait_drain(UINT hctx)
{
    dxg_ctx_wait_t w;
    UINT idx;
    static LONG timeouts;
    if (!dxg_is_ctx(hctx)) return;
    idx = hctx - KMT_CTX_BASE;
    dxg_tbl_lock();
    if (idx >= dxg_ctx_waits_cap || !dxg_ctx_waits[idx].n) { dxg_tbl_unlock(); return; }
    w = dxg_ctx_waits[idx];
    dxg_ctx_waits[idx].n = 0;
    dxg_tbl_unlock();
    for (UINT i = 0; i < w.n; i++) {
        UINT s = w.w[i].s, nd = 0, kf = 0, tries = 0;
        volatile UINT64 *vp = NULL;
        for (;;) {
            dxg_tbl_lock();
            if (s < dxg_syncs_cap && dxg_syncs[s].used) {
                vp = dxg_sync_val_ptr(s);
                nd = dxg_syncs[s].last_node; kf = dxg_syncs[s].last_kmt_fence;
            } else vp = NULL;
            dxg_tbl_unlock();
            if (!vp || *vp >= w.w[i].v) break;
            if (kf && nd < DXG_MAX_NODES && !dxg_node_fence_done(nd, kf)) dxg_wait_kmt_fence(nd, kf);
            else {
                LARGE_INTEGER d;
                if (++tries > 1000) {
                    if (InterlockedIncrement(&timeouts) <= 8) {
                        char line[160];
                        _snprintf(line, sizeof(line), "[DXGHOST] GPU wait of ctx 0x%x: sync 0x%x stayed at %llu < %llu for 1 s - submitted anyway\n",
                                  hctx, KMT_SYNC_BASE + s, (unsigned long long)*vp, (unsigned long long)w.w[i].v);
                        dxg_log(line);
                    }
                    break;
                }
                d.QuadPart = -10000;
                NtDelayExecution(FALSE, &d);
            }
        }
    }
}

static void dxg_signal_kmt_fence(UINT s, UINT node, UINT kmt_fence, UINT64 val)
{
    volatile UINT64 *vp;
    UINT hdev = 0;
    dxg_tbl_lock();
    vp = dxg_sync_val_ptr(s);
    if (s < dxg_syncs_cap) {
        hdev = dxg_syncs[s].hDevice;
        dxg_syncs[s].last_node = node;
        dxg_syncs[s].last_kmt_fence = kmt_fence;
    }
    dxg_tbl_unlock();
    if (dxg_node_fence_done(node, kmt_fence)) {
        if (val > *vp) *vp = val;
        return;
    }
    if (s >= KMT_FENCE_SLOTS) {
        dxg_wait_kmt_fence(node, kmt_fence);
        if (val > *vp) *vp = val;
        return;
    }
    {
        unsigned char rq_buf[KMT_REQ_HEAD + sizeof(UINT64)];
        unsigned char rp_buf[KMT_REP_HEAD];
        kmt_req_t *rq = (kmt_req_t *)rq_buf;
        memset(rq_buf, 0, KMT_REQ_HEAD);
        rq->op = KMT_OP_SIGNAL_FENCE;
        rq->handle = hdev;
        rq->handle2 = kmt_fence;
        rq->type = node;
        rq->flags = s;
        rq->size = sizeof(UINT64);
        memcpy(rq_buf + KMT_REQ_HEAD, &val, sizeof(UINT64));
        if (dxg_call_ex(rq_buf, KMT_REQ_HEAD + sizeof(UINT64), rp_buf, KMT_REP_HEAD)) {
            if (val > *vp) *vp = val;
        }
    }
}
typedef struct { int used; UINT hDevice, handle, sec_id, sec_off, lock_cnt; ULONGLONG size; void *cpu_va, *map_base; HANDLE sec;
                 void *sysmem; ULONGLONG sysmem_size; HANDLE sysmem_sec;   /* program memory the allocation's pages lie over */
               } dxg_alloc_t;
static dxg_alloc_t *dxg_allocs;        static UINT dxg_allocs_cap;
typedef struct { int used; UINT sec_id, lock_cnt, lru; HANDLE sec; void *base; } dxg_slab_t;
static dxg_slab_t *dxg_slabs;          static UINT dxg_slabs_cap;
static UINT dxg_slab_lru;
static UINT dxg_slab_mapped_cnt;
#define DXG_WOW64_MAX_MAPPED_SLABS 12u  /* keep unlocked texture slabs evicted on 32-bit WoW64 to preserve <2 GB VA */

/* 32-bit programs: views of allocations are unmapped at the unlock / when many are mapped, to save address
   space.  MYOS_DXG_KEEPVIEWS=1 keeps every view until its allocation goes, like in a 64-bit program (a driver
   that goes on using a pointer after the unlock needs that). */
__declspec(dllimport) const char *myos_getenv(const char *key);
static int dxg_views_short(void)
{
    static int keep = -1;
    if (keep < 0) {
        const char *v = myos_getenv("MYOS_DXG_KEEPVIEWS");
        keep = (v && v[0] == '1') ? 1 : 0;
        if (keep && dxg_is_wow64()) dxg_log("[DXGHOST] views of allocations stay mapped after the unlock (MYOS_DXG_KEEPVIEWS)\n");
    }
    return dxg_is_wow64() && !keep;
}

static int dxg_slab_find_locked(UINT sec_id)
{
    for (UINT i = 0; i < dxg_slabs_cap; i++)
        if (dxg_slabs[i].used && dxg_slabs[i].sec_id == sec_id) return (int)i;
    return -1;
}

static int dxg_slab_evict_one_locked(UINT keep_sec_id)
{
    int victim = -1;
    UINT best_lru = ~0u;
    for (UINT i = 0; i < dxg_slabs_cap; i++) {
        if (dxg_slabs[i].used && dxg_slabs[i].base && dxg_slabs[i].lock_cnt == 0 &&
            dxg_slabs[i].sec_id != keep_sec_id && dxg_slabs[i].lru < best_lru) {
            best_lru = dxg_slabs[i].lru;
            victim = (int)i;
        }
    }
    if (victim < 0) return 0;
    NtUnmapViewOfSection((HANDLE)(LONG_PTR)-1, dxg_slabs[victim].base);
    if (dxg_slabs[victim].sec) NtClose(dxg_slabs[victim].sec);
    memset(&dxg_slabs[victim], 0, sizeof(dxg_slabs[victim]));
    if (dxg_slab_mapped_cnt) dxg_slab_mapped_cnt--;
    return 1;
}

static void dxg_slab_prune_unused_locked(void)
{
    for (UINT k = 0; k < dxg_slabs_cap; k++) {
        if (!dxg_slabs[k].used) continue;
        int any = 0;
        for (UINT i = 0; i < dxg_allocs_cap; i++) {
            if (dxg_allocs[i].used && (dxg_allocs[i].sec_off & KMT_SEC_OFF_SLAB_BIT) &&
                dxg_allocs[i].sec_id == dxg_slabs[k].sec_id) {
                any = 1;
                break;
            }
        }
        if (!any) {
            if (dxg_slabs[k].base) {
                NtUnmapViewOfSection((HANDLE)(LONG_PTR)-1, dxg_slabs[k].base);
                if (dxg_slab_mapped_cnt) dxg_slab_mapped_cnt--;
            }
            if (dxg_slabs[k].sec) NtClose(dxg_slabs[k].sec);
            memset(&dxg_slabs[k], 0, sizeof(dxg_slabs[k]));
        }
    }
}

__declspec(dllimport) int myos_munmap(void *addr, unsigned long long size);
__declspec(dllimport) void *myos_mmap(void *addr, unsigned long long size, unsigned int prot, unsigned int flags);
__declspec(dllimport) unsigned long long myos_map_view_of_file_ex(int mapping_id, unsigned long long offset,
                                                                  unsigned long long size, unsigned long long base_addr);
__declspec(dllimport) int myos_unmap_view_of_file_range(unsigned long long vaddr, unsigned long long size);

/* The allocation goes: the program gets ordinary memory of its own back at the address its memory had (see
   dxg_alloc_adopt_sysmem), with the contents it had last - it will free that memory itself. */
static void dxg_alloc_return_sysmem(dxg_alloc_t *a)
{
    void *keep;
    if (!a->sysmem) return;
    keep = dxg_heap_alloc((size_t)a->sysmem_size);
    if (keep) memcpy(keep, a->sysmem, (size_t)a->sysmem_size);
    if (!myos_unmap_view_of_file_range((ULONG_PTR)a->sysmem, a->sysmem_size)) {
        void *back = myos_mmap(a->sysmem, a->sysmem_size, 3 /* read + write */, 1 /* at this address */);
        if (back == a->sysmem && keep) memcpy(a->sysmem, keep, (size_t)a->sysmem_size);
        if (back != a->sysmem) {
            char line[160];
            _snprintf(line, sizeof(line), "[DXGHOST] allocation 0x%x: the program's memory at %p did not come back (%p)\n", a->handle, a->sysmem, back);
            dxg_log(line);
        }
    }
    if (keep) dxg_heap_free(keep);
    if (a->sysmem_sec) NtClose(a->sysmem_sec);
    a->sysmem = NULL; a->sysmem_size = 0; a->sysmem_sec = NULL;
}

static void dxg_alloc_unmap_locked(dxg_alloc_t *a)
{
    dxg_alloc_return_sysmem(a);
    if (a->sec_off & KMT_SEC_OFF_SLAB_BIT) {
        if (a->map_base) {
            /* 32-bit WoW64 per-allocation slice view */
            NtUnmapViewOfSection((HANDLE)(LONG_PTR)-1, a->map_base);
        } else if (a->lock_cnt > 0) {
            /* 64-bit whole-slab view */
            int k = dxg_slab_find_locked(a->sec_id);
            if (k >= 0) {
                if (dxg_slabs[k].lock_cnt >= a->lock_cnt) dxg_slabs[k].lock_cnt -= a->lock_cnt;
                else dxg_slabs[k].lock_cnt = 0;
            }
        }
    } else {
        if (a->map_base) NtUnmapViewOfSection((HANDLE)(LONG_PTR)-1, a->map_base);
        else if (a->cpu_va) NtUnmapViewOfSection((HANDLE)(LONG_PTR)-1, a->cpu_va);
        if (a->sec) NtClose(a->sec);
    }
    a->cpu_va = NULL;
    a->map_base = NULL;
    a->sec = NULL;
    a->lock_cnt = 0;
}
typedef struct {
    int used, refcnt;
    UINT hDevice, hResource, num_allocs;
    UINT hAlloc[KMT_ALLOC_BATCH_MAX];
    UINT runtime_size, res_priv_size, alloc_priv_size[KMT_ALLOC_BATCH_MAX];
    void *runtime_data, *res_priv_data, *alloc_priv_data[KMT_ALLOC_BATCH_MAX];
} dxg_res_t;
static dxg_res_t *dxg_res;             static UINT dxg_res_cap;
typedef struct { int used; HANDLE nt_handle; UINT hResource; } dxg_share_t;
static dxg_share_t *dxg_shares;        static UINT dxg_shares_cap;

static void dxg_res_free_slot(int idx)
{
    if (idx < 0 || (UINT)idx >= dxg_res_cap || !dxg_res[idx].used) return;
    if (dxg_res[idx].runtime_data) dxg_heap_free(dxg_res[idx].runtime_data);
    if (dxg_res[idx].res_priv_data) dxg_heap_free(dxg_res[idx].res_priv_data);
    for (UINT i = 0; i < KMT_ALLOC_BATCH_MAX; i++)
        if (dxg_res[idx].alloc_priv_data[i]) dxg_heap_free(dxg_res[idx].alloc_priv_data[i]);
    memset(&dxg_res[idx], 0, sizeof(dxg_res[idx]));
}

static int dxg_res_find(UINT hResource)
{
    if (dxg_is_res(hResource)) {
        UINT idx = hResource - KMT_RES_BASE;
        if (idx < dxg_res_cap && dxg_res[idx].used && dxg_res[idx].hResource == hResource) return (int)idx;
    }
    for (UINT i = 0; i < dxg_res_cap; i++)
        if (dxg_res[i].used && dxg_res[i].hResource == hResource) return (int)i;
    return -1;
}

int myos_dxg_destroy_device(D3DKMT_HANDLE device, NTSTATUS *status)
{
    if (!dxg_is_dev(device)) return 0;
    dxg_tbl_lock();
    for (UINT i = 0; i < dxg_res_cap; i++) if (dxg_res[i].used && dxg_res[i].hDevice == device) dxg_res_free_slot((int)i);
    for (UINT i = 0; i < dxg_allocs_cap; i++) {
        if (dxg_allocs[i].used && dxg_allocs[i].hDevice == device) {
            dxg_alloc_unmap_locked(&dxg_allocs[i]);
            dxg_allocs[i].used = 0;
        }
    }
    dxg_slab_prune_unused_locked();
    for (UINT i = 0; i < dxg_pqs_cap; i++) if (dxg_pqs[i].used && dxg_pqs[i].hDevice == device) dxg_pqs[i].used = 0;
    for (UINT i = 0; i < dxg_syncs_cap; i++) if (dxg_syncs[i].used && dxg_syncs[i].hDevice == device) dxg_syncs[i].used = 0;
    dxg_tbl_unlock();
    *status = dxg_simple(KMT_OP_DESTROY_DEVICE, 0, device, NULL);
    return 1;
}

static void dxg_ensure_fence_page(UINT hDevice)
{
    static const WCHAR hex[] = {'0','1','2','3','4','5','6','7','8','9','a','b','c','d','e','f'};
    static const WCHAR pfx[] = {'\\','B','a','s','e','N','a','m','e','d','O','b','j','e','c','t','s','\\','M','y','o','s','D','x','g','A','_',0};
    kmt_req_t *rq;
    kmt_rep_t *rp;
    if (!dxg_is_dev(hDevice)) return;
    if (dxg_fence_page_tried == 2) return;
    if (InterlockedCompareExchange((volatile LONG *)&dxg_fence_page_tried, 1, 0) != 0) {
        while (dxg_fence_page_tried == 1) {
            LARGE_INTEGER d;
            d.QuadPart = -10000;
            NtDelayExecution(FALSE, &d);
        }
        return;
    }
    rq = dxg_heap_alloc(sizeof(*rq)); rp = dxg_heap_alloc(sizeof(*rp));
    if (!rq || !rp) {
        if (rq) dxg_heap_free(rq);
        if (rp) dxg_heap_free(rp);
        InterlockedExchange((volatile LONG *)&dxg_fence_page_tried, 2);
        return;
    }
    memset(rq, 0, KMT_REQ_HEAD);
    rq->op = KMT_OP_CREATE_FENCE_PAGE;
    rq->handle = hDevice;
    if (!dxg_call(rq, rp) && rp->u.raw[0] && rp->u.raw[1]) {
        WCHAR wname[64];
        int pos = 0;
        UINT sid = (UINT)rp->u.raw[0];
        UNICODE_STRING us;
        OBJECT_ATTRIBUTES oa;
        HANDLE sec = NULL;
        void *view = NULL;
        SIZE_T vsize = 0;
        for (int i = 0; pfx[i]; i++) wname[pos++] = pfx[i];
        for (int sh = 28; sh >= 0; sh -= 4) wname[pos++] = hex[(sid >> sh) & 0xf];
        wname[pos] = 0;
        us.Buffer = wname; us.Length = (USHORT)(pos * sizeof(WCHAR)); us.MaximumLength = us.Length + sizeof(WCHAR);
        InitializeObjectAttributes(&oa, &us, OBJ_CASE_INSENSITIVE, NULL, NULL);
        if (!NtOpenSection(&sec, SECTION_MAP_READ | SECTION_MAP_WRITE, &oa)) {
            if (!NtMapViewOfSection(sec, (HANDLE)(LONG_PTR)-1, &view, dxg_map_zero_bits(), 0, NULL, &vsize, ViewShare, 0, PAGE_READWRITE) && view) {
                dxg_fence_sec = sec;
                dxg_fence_vals = (volatile UINT64 *)view;
                dxg_fence_gpu_base = rp->u.raw[1];
                {
                    char line[128];
                    _snprintf(line, sizeof(line), "[DXGHOST] FencePage mapped: cpu=%p gpu=0x%llx (sec %u)\n",
                              view, (unsigned long long)dxg_fence_gpu_base, sid);
                    dxg_log(line);
                }
            } else NtClose(sec);
        }
    }
    dxg_heap_free(rq); dxg_heap_free(rp);
    InterlockedExchange((volatile LONG *)&dxg_fence_page_tried, 2);
}

/* caller must hold dxg_tbl_lock (and have called dxg_ensure_fence_page beforehand) */
static int dxg_alloc_sync_locked(UINT hDevice, UINT type, UINT64 init_val, volatile UINT64 **out_vp)
{
    for (UINT i = 0; i < dxg_syncs_cap; i++) {
        if (!dxg_syncs[i].used) {
            volatile UINT64 *vp = dxg_sync_val_ptr(i);
            dxg_syncs[i].used = 1; dxg_syncs[i].hDevice = hDevice; dxg_syncs[i].type = type;
            dxg_syncs[i].last_node = 0; dxg_syncs[i].last_kmt_fence = 0; dxg_syncs[i].cpu_event = NULL;
            *vp = init_val;
            if (out_vp) *out_vp = vp;
            return (int)i;
        }
    }
    UINT old = dxg_syncs_cap;
    if (!dxg_grow_table((void **)&dxg_syncs, &dxg_syncs_cap, sizeof(dxg_sync_t), 256)) return -1;
    {
        volatile UINT64 *vp = dxg_sync_val_ptr(old);
        dxg_syncs[old].used = 1; dxg_syncs[old].hDevice = hDevice; dxg_syncs[old].type = type;
        dxg_syncs[old].last_node = 0; dxg_syncs[old].last_kmt_fence = 0; dxg_syncs[old].cpu_event = NULL;
        *vp = init_val;
        if (out_vp) *out_vp = vp;
    }
    return (int)old;
}

static UINT64 dxg_bump_pq_fence(UINT hPagingQueue)
{
    volatile UINT64 *vp = NULL;
    if (!dxg_is_pq(hPagingQueue)) return 1;
    UINT q = hPagingQueue - KMT_PQ_BASE;
    dxg_tbl_lock();
    if (q < dxg_pqs_cap && dxg_pqs[q].used)
        vp = dxg_sync_val_ptr(dxg_pqs[q].sync_idx);
    dxg_tbl_unlock();
    return vp ? (UINT64)InterlockedIncrement64((volatile LONG64 *)vp) : 1;
}

static UINT dxg_pq_device(UINT hPagingQueue)
{
    UINT dev;
    if (!dxg_is_pq(hPagingQueue)) return 0;
    UINT q = hPagingQueue - KMT_PQ_BASE;
    dxg_tbl_lock();
    dev = (q < dxg_pqs_cap && dxg_pqs[q].used) ? dxg_pqs[q].hDevice : 0;
    dxg_tbl_unlock();
    return dev;
}

/* D3DKMTCreatePagingQueue */
typedef struct {
    D3DKMT_HANDLE hDevice;
    UINT Priority;
    D3DKMT_HANDLE hPagingQueue;
    D3DKMT_HANDLE hSyncObject;
    void *FenceValueCPUVirtualAddress;
    UINT PhysicalAdapterIndex;
    UINT pad;
} DXG_CREATEPAGINGQUEUE;

NTSTATUS WINAPI NtGdiDdDDICreatePagingQueue( void *arg )
{
    DXG_CREATEPAGINGQUEUE *p = arg;
    int q = -1, s;
    volatile UINT64 *vp = NULL;
    if (!p || !dxg_is_dev(p->hDevice)) return STATUS_INVALID_PARAMETER;
    dxg_ensure_fence_page(p->hDevice);
    dxg_tbl_lock();
    for (UINT i = 0; i < dxg_pqs_cap; i++) if (!dxg_pqs[i].used) { q = (int)i; break; }
    if (q < 0) {
        UINT old = dxg_pqs_cap;
        if (!dxg_grow_table((void **)&dxg_pqs, &dxg_pqs_cap, sizeof(dxg_pq_t), 64)) {
            dxg_tbl_unlock();
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        q = (int)old;
    }
    s = dxg_alloc_sync_locked(p->hDevice, 5 /* D3DDDI_MONITORED_FENCE */, 0, &vp);
    if (s < 0) {
        dxg_tbl_unlock();
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    dxg_pqs[q].used = 1; dxg_pqs[q].hDevice = p->hDevice; dxg_pqs[q].sync_idx = (UINT)s;
    dxg_tbl_unlock();
    p->hPagingQueue = KMT_PQ_BASE + (UINT)q;
    p->hSyncObject = KMT_SYNC_BASE + (UINT)s;
    p->FenceValueCPUVirtualAddress = (void *)vp;
    {
        char line[128];
        _snprintf(line, sizeof(line), "[DXGHOST] CreatePagingQueue(dev 0x%x) -> pq 0x%x sync 0x%x fence %p\n",
                  p->hDevice, p->hPagingQueue, p->hSyncObject, p->FenceValueCPUVirtualAddress);
        dxg_log(line);
    }
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtGdiDdDDIDestroyPagingQueue( void *arg )
{
    UINT *hpq = arg;
    if (!hpq || !dxg_is_pq(*hpq)) return STATUS_INVALID_PARAMETER;
    UINT q = *hpq - KMT_PQ_BASE;
    dxg_tbl_lock();
    if (q < dxg_pqs_cap && dxg_pqs[q].used) {
        UINT s = dxg_pqs[q].sync_idx;
        if (s < dxg_syncs_cap) dxg_syncs[s].used = 0;
        dxg_pqs[q].used = 0;
    }
    dxg_tbl_unlock();
    return STATUS_SUCCESS;
}

/* Sync objects (hooked from d3dkmt.c) */
int myos_dxg_create_sync_object2(D3DKMT_CREATESYNCHRONIZATIONOBJECT2 *params, NTSTATUS *status)
{
    int s;
    volatile UINT64 *vp = NULL;
    if (!params || !dxg_is_dev(params->hDevice)) return 0;
    dxg_ensure_fence_page(params->hDevice);
    dxg_tbl_lock();
    s = dxg_alloc_sync_locked(params->hDevice, params->Info.Type,
                              params->Info.Type == D3DDDI_MONITORED_FENCE ? params->Info.MonitoredFence.InitialFenceValue :
                              params->Info.Type == D3DDDI_FENCE ? params->Info.Fence.FenceValue : 0,
                              &vp);
    if (s >= 0 && params->Info.Type == D3DDDI_CPU_NOTIFICATION)
        dxg_syncs[s].cpu_event = params->Info.CPUNotification.Event;
    dxg_tbl_unlock();
    if (s < 0) { *status = STATUS_INSUFFICIENT_RESOURCES; return 1; }
    params->hSyncObject = KMT_SYNC_BASE + (UINT)s;
    if (params->Info.Type == D3DDDI_MONITORED_FENCE) {
        params->Info.MonitoredFence.FenceValueCPUVirtualAddress = (void *)vp;
        params->Info.MonitoredFence.FenceValueGPUVirtualAddress = dxg_fence_gpu_base + (UINT64)(s < KMT_FENCE_SLOTS ? s : 0) * (KMT_FENCE_STRIDE_QW * 8ULL);
    } else if (params->Info.Type == D3DDDI_PERIODIC_MONITORED_FENCE) {
        params->Info.PeriodicMonitoredFence.FenceValueCPUVirtualAddress = (void *)vp;
        params->Info.PeriodicMonitoredFence.FenceValueGPUVirtualAddress = dxg_fence_gpu_base + (UINT64)(s < KMT_FENCE_SLOTS ? s : 0) * (KMT_FENCE_STRIDE_QW * 8ULL);
    }
    *status = STATUS_SUCCESS;
    {
        static int logged;
        if (logged++ < 20) {
            char line[128];
            _snprintf(line, sizeof(line), "[DXGHOST] CreateSyncObject2(dev 0x%x, type %u) -> 0x%x\n",
                      params->hDevice, params->Info.Type, params->hSyncObject);
            dxg_log(line);
        }
    }
    return 1;
}

int myos_dxg_destroy_sync_object(D3DKMT_HANDLE sync, NTSTATUS *status)
{
    if (!dxg_is_sync(sync)) return 0;
    UINT s = sync - KMT_SYNC_BASE;
    dxg_tbl_lock();
    if (s < dxg_syncs_cap) dxg_syncs[s].used = 0;
    dxg_tbl_unlock();
    *status = STATUS_SUCCESS;
    return 1;
}

int myos_dxg_signal_sync_from_cpu(const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU *params, NTSTATUS *status)
{
    if (!params || !dxg_is_dev(params->hDevice)) return 0;
    dxg_tbl_lock();
    for (UINT i = 0; i < params->ObjectCount; i++) {
        UINT h = params->ObjectHandleArray[i];
        if (dxg_is_sync(h)) {
            UINT s = h - KMT_SYNC_BASE;
            if (s < dxg_syncs_cap && dxg_syncs[s].used)
                *dxg_sync_val_ptr(s) = params->FenceValueArray[i];
        }
    }
    dxg_tbl_unlock();
    *status = STATUS_SUCCESS;
    return 1;
}

int myos_dxg_wait_sync_from_cpu(const D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *params, NTSTATUS *status)
{
    if (!params || !dxg_is_dev(params->hDevice)) return 0;
    if (dxg_fence_sec && params->ObjectHandleArray && params->FenceValueArray) {
        int wait_any = (params->Flags.Value & 1u) != 0;
        for (UINT i = 0; i < params->ObjectCount; i++) {
            UINT h = params->ObjectHandleArray[i];
            UINT64 target = params->FenceValueArray[i];
            volatile UINT64 *vp = NULL;
            UINT nd = 0, kf = 0;
            if (!dxg_is_sync(h)) continue;
            UINT s = h - KMT_SYNC_BASE;
            dxg_tbl_lock();
            if (s < dxg_syncs_cap && dxg_syncs[s].used) {
                vp = dxg_sync_val_ptr(s);
                nd = dxg_syncs[s].last_node < DXG_MAX_NODES ? dxg_syncs[s].last_node : dxg_last_submit_node;
                kf = dxg_syncs[s].last_kmt_fence;
            }
            dxg_tbl_unlock();
            if (!vp || *vp >= target) { if (wait_any) break; continue; }
            /* Phase 1: zero-syscall user spin while GPU interrupt updates shared FencePage directly */
            for (int sp = 0; sp < 4000 && *vp < target; sp++) dxg_cpu_pause();
            /* Phase 2: non-blocking wait loop (keeps winedevice.exe IRP thread free for concurrent submits) */
            for (int ms = 0; ms < 1500 && *vp < target; ms++) {
                if ((ms & 7) == 0) {
                    dxg_tbl_lock();
                    if (s < dxg_syncs_cap && dxg_syncs[s].used) {
                        nd = dxg_syncs[s].last_node < DXG_MAX_NODES ? dxg_syncs[s].last_node : dxg_last_submit_node;
                        kf = dxg_syncs[s].last_kmt_fence;
                    }
                    dxg_tbl_unlock();
                    dxg_poll_kmt_fence(kf ? nd : 0, kf);
                    if (*vp >= target) break;
                }
                {
                    LARGE_INTEGER d;
                    d.QuadPart = -10000;
                    NtDelayExecution(FALSE, &d);
                }
            }
            if (*vp < target && kf) dxg_wait_kmt_fence(nd, kf);
            if (wait_any && *vp >= target) break;
        }
    }
    if (params->hAsyncEvent) NtSetEvent(params->hAsyncEvent, NULL);
    *status = STATUS_SUCCESS;
    return 1;
}

/* Allocations (hooked from d3dkmt.c) */
static int dxg_alloc_find(UINT handle)
{
    if (dxg_is_alloc(handle)) {
        UINT idx = handle - KMT_ALLOC_BASE;
        if (idx < dxg_allocs_cap && dxg_allocs[idx].used && dxg_allocs[idx].handle == handle) return (int)idx;
    }
    for (UINT i = 0; i < dxg_allocs_cap; i++) if (dxg_allocs[i].used && dxg_allocs[i].handle == handle) return (int)i;
    return -1;
}

/* ---- an allocation over memory the program already has (D3DKMT_CREATEALLOCATIONFLAGS.ExistingSysMem,
   D3DDDI_ALLOCATIONINFO.pSystemMem) -------------------------------------------------------------------------------
   Windows uses the program's own pages as the allocation's backing store: what the program writes there is what the
   GPU reads.  Here every allocation's backing store is a section of the driver host, so the section's pages are put
   in the place of the program's pages: their contents are copied into the section, the pages are unmapped and a view
   of the section is mapped at the same address.  Intel's user-mode drivers of 2026 keep the top level of the
   translation table for compressed surfaces in such memory; without this the GPU saw an empty table and stopped at
   the first cache flush after rendering (Latitude 5430, 2026-12-15).  The range must be whole pages of a mapping of
   the program's own; anything else is left as it was and named in the log. */
static NTSTATUS dxg_alloc_lock_cpu_va(UINT handle, int track_lock, void **out_va);
static NTSTATUS dxg_open_named_section(UINT sec_id, HANDLE *out_sec);

static void dxg_alloc_adopt_sysmem(UINT handle, void *sysmem)
{
    void *view = NULL;
    HANDLE sec = NULL;
    UINT sec_id = 0, sec_off = 0;
    ULONGLONG size = 0, off, got;
    char line[240];
    NTSTATUS st;
    int s, id = -1;
    dxg_tbl_lock();
    s = dxg_alloc_find(handle);
    if (s >= 0) { sec_id = dxg_allocs[s].sec_id; sec_off = dxg_allocs[s].sec_off; size = dxg_allocs[s].size; }
    dxg_tbl_unlock();
    if (s < 0 || !sysmem) return;
    off = (sec_off & KMT_SEC_OFF_SLAB_BIT) ? (sec_off & KMT_SEC_OFF_MASK) : 0;
    size = (size + 0xfff) & ~0xfffULL;
    if (((ULONG_PTR)sysmem & 0xfff) || (off & 0xfff) || !size) {
        _snprintf(line, sizeof(line), "[DXGHOST] allocation 0x%x over the program's memory at %p (0x%llx bytes): not whole pages - the GPU does not see that memory\n",
                  handle, sysmem, size);
        dxg_log(line);
        return;
    }
    st = dxg_alloc_lock_cpu_va(handle, 0, &view);
    if (!st && view) st = dxg_open_named_section(sec_id, &sec);
    if (!st && sec) id = myos_nth_section_id(sec);
    if (st || !view || id < 0) {
        _snprintf(line, sizeof(line), "[DXGHOST] allocation 0x%x over the program's memory at %p: its section could not be mapped (0x%08x, id %d) - the GPU does not see that memory\n",
                  handle, sysmem, (unsigned)st, id);
        dxg_log(line);
        if (sec) NtClose(sec);
        return;
    }
    memcpy(view, sysmem, (size_t)size);
    if (myos_munmap(sysmem, size)) {
        _snprintf(line, sizeof(line), "[DXGHOST] allocation 0x%x over the program's memory at %p (0x%llx bytes): the pages are not a mapping of the program's own - the GPU does not see that memory\n",
                  handle, sysmem, size);
        dxg_log(line);
        NtClose(sec);
        return;
    }
    got = myos_map_view_of_file_ex(id, off, size, (ULONG_PTR)sysmem);
    if (got != (ULONG_PTR)sysmem) {                       /* put ordinary memory back, with what was in it */
        void *back = myos_mmap(sysmem, size, 3 /* read + write */, 1 /* at this address */);
        if (back == sysmem) memcpy(sysmem, view, (size_t)size);
        _snprintf(line, sizeof(line), "[DXGHOST] allocation 0x%x over the program's memory at %p: the section view did not go there (0x%llx)%s\n",
                  handle, sysmem, got, back == sysmem ? "; the memory is the program's own again" : "; THE MEMORY IS GONE");
        dxg_log(line);
        NtClose(sec);
        return;
    }
    {
        static int logged;
        if (logged++ < 16) {
            _snprintf(line, sizeof(line), "[DXGHOST] allocation 0x%x lies over the program's memory at %p (0x%llx bytes): the allocation's pages are mapped there now\n",
                      handle, sysmem, size);
            dxg_log(line);
        }
    }
    dxg_tbl_lock();                                       /* given back when the allocation is destroyed */
    s = dxg_alloc_find(handle);
    if (s >= 0) { dxg_allocs[s].sysmem = sysmem; dxg_allocs[s].sysmem_size = size; dxg_allocs[s].sysmem_sec = sec; }
    dxg_tbl_unlock();
}

int myos_dxg_create_allocation(D3DKMT_CREATEALLOCATION *params, int is_v2, NTSTATUS *status)
{
    kmt_req_t *rq;
    kmt_rep_t *rp;
    kmt_alloc_req_t *ar;
    kmt_alloc_rep_t *rep;
    UINT off, n;
    if (!params || !dxg_is_dev(params->hDevice)) return 0;
    n = params->NumAllocations;
    if (!n || n > KMT_ALLOC_BATCH_MAX || !params->pAllocationInfo) { *status = STATUS_INVALID_PARAMETER; return 1; }
    rq = dxg_heap_alloc(sizeof(*rq)); rp = dxg_heap_alloc(sizeof(*rp));
    if (!rq || !rp) { if (rq) dxg_heap_free(rq); if (rp) dxg_heap_free(rp); *status = STATUS_NO_MEMORY; return 1; }
    memset(rq, 0, KMT_REQ_HEAD + sizeof(kmt_alloc_req_t));
    rq->op = KMT_OP_CREATE_ALLOCATION;
    rq->handle = params->hDevice;
    ar = (kmt_alloc_req_t *)rq->data;
    ar->num_allocs = n;
    ar->create_flags = *(const UINT *)&params->Flags;
    off = sizeof(kmt_alloc_req_t);
    if (params->pPrivateDriverData && params->PrivateDriverDataSize) {
        if (off + params->PrivateDriverDataSize > MYOS_KMT_DATA_MAX) { dxg_heap_free(rq); dxg_heap_free(rp); *status = STATUS_INVALID_PARAMETER; return 1; }
        ar->res_priv_size = params->PrivateDriverDataSize;
        memcpy(rq->data + off, params->pPrivateDriverData, params->PrivateDriverDataSize);
        off += params->PrivateDriverDataSize;
    }
    for (UINT i = 0; i < n; i++) {
        void *pdata = is_v2 ? params->pAllocationInfo2[i].pPrivateDriverData : params->pAllocationInfo[i].pPrivateDriverData;
        UINT psize = is_v2 ? params->pAllocationInfo2[i].PrivateDriverDataSize : params->pAllocationInfo[i].PrivateDriverDataSize;
        ar->alloc_flags[i] = is_v2 ? params->pAllocationInfo2[i].Flags.Value : params->pAllocationInfo[i].Flags.Value;
        if ((is_v2 ? params->pAllocationInfo2[i].pSystemMem : params->pAllocationInfo[i].pSystemMem) && !params->Flags.ExistingSection)
            rq->type = KMT_ALLOC_OWN_MEMORY;              /* the host notes: this program's driver keeps tables in its own memory */
        ar->vidpn_src[i] = is_v2 ? params->pAllocationInfo2[i].VidPnSourceId : params->pAllocationInfo[i].VidPnSourceId;
        if (pdata && psize) {
            if (off + psize > MYOS_KMT_DATA_MAX) { dxg_heap_free(rq); dxg_heap_free(rp); *status = STATUS_INVALID_PARAMETER; return 1; }
            ar->alloc_priv_size[i] = psize;
            memcpy(rq->data + off, pdata, psize);
            off += psize;
        }
    }
    rq->size = off;
    *status = dxg_call(rq, rp);
    if (!*status && rp->size >= sizeof(kmt_alloc_rep_t)) {
        rep = (kmt_alloc_rep_t *)rp->data;
        if (rep->hResource) {
            params->hResource = rep->hResource;
            if (params->Flags.CreateShared && !params->Flags.NtSecuritySharing)
                params->hGlobalShare = rep->hResource;
        }
        UINT pout = sizeof(kmt_alloc_rep_t);
        dxg_tbl_lock();
        for (UINT i = 0; i < n && i < rep->num_allocs; i++) {
            if (is_v2) params->pAllocationInfo2[i].hAllocation = rep->hAlloc[i];
            else params->pAllocationInfo[i].hAllocation = rep->hAlloc[i];
            if (rep->out_priv_size[i] && pout + rep->out_priv_size[i] <= rp->size) {
                void *pdata = is_v2 ? params->pAllocationInfo2[i].pPrivateDriverData : params->pAllocationInfo[i].pPrivateDriverData;
                UINT psize = is_v2 ? params->pAllocationInfo2[i].PrivateDriverDataSize : params->pAllocationInfo[i].PrivateDriverDataSize;
                if (pdata && psize >= rep->out_priv_size[i])
                    memcpy(pdata, rp->data + pout, rep->out_priv_size[i]);
                pout += rep->out_priv_size[i];
            }
            int slot = dxg_alloc_find(rep->hAlloc[i]);
            if (slot >= 0) {
                dxg_alloc_unmap_locked(&dxg_allocs[slot]);
                dxg_allocs[slot].used = 0;
            } else {
                UINT pref = rep->hAlloc[i] - KMT_ALLOC_BASE;
                if (dxg_is_alloc(rep->hAlloc[i]) && pref >= dxg_allocs_cap)
                    dxg_grow_table((void **)&dxg_allocs, &dxg_allocs_cap, sizeof(dxg_alloc_t), pref + 1u);
                if (dxg_is_alloc(rep->hAlloc[i]) && pref < dxg_allocs_cap && !dxg_allocs[pref].used) slot = (int)pref;
                else {
                    for (UINT j = 0; j < dxg_allocs_cap; j++) if (!dxg_allocs[j].used) { slot = (int)j; break; }
                    if (slot < 0) {
                        UINT old = dxg_allocs_cap;
                        if (dxg_grow_table((void **)&dxg_allocs, &dxg_allocs_cap, sizeof(dxg_alloc_t), 512)) slot = (int)old;
                    }
                }
            }
            if (slot >= 0) {
                dxg_allocs[slot].used = 1;
                dxg_allocs[slot].hDevice = params->hDevice;
                dxg_allocs[slot].handle = rep->hAlloc[i];
                dxg_allocs[slot].sec_id = rep->sec_id[i];
                dxg_allocs[slot].sec_off = rep->sec_off[i];
                dxg_allocs[slot].size = rep->size[i];
                dxg_allocs[slot].cpu_va = NULL;
                dxg_allocs[slot].map_base = NULL;
                dxg_allocs[slot].sec = NULL;
                dxg_allocs[slot].lock_cnt = 0;
                dxg_allocs[slot].sysmem = NULL; dxg_allocs[slot].sysmem_size = 0; dxg_allocs[slot].sysmem_sec = NULL;
            }
        }
        if (rep->hResource) {
            int rslot = dxg_res_find(rep->hResource);
            if (rslot >= 0) dxg_res_free_slot(rslot);
            else {
                UINT pref = rep->hResource - KMT_RES_BASE;
                if (dxg_is_res(rep->hResource) && pref >= dxg_res_cap)
                    dxg_grow_table((void **)&dxg_res, &dxg_res_cap, sizeof(dxg_res_t), pref + 1u);
                if (dxg_is_res(rep->hResource) && pref < dxg_res_cap && !dxg_res[pref].used) rslot = (int)pref;
                else {
                    for (UINT j = 0; j < dxg_res_cap; j++) if (!dxg_res[j].used) { rslot = (int)j; break; }
                    if (rslot < 0) {
                        UINT old = dxg_res_cap;
                        if (dxg_grow_table((void **)&dxg_res, &dxg_res_cap, sizeof(dxg_res_t), 256)) rslot = (int)old;
                    }
                }
            }
            if (rslot >= 0) {
                dxg_res_t *r = &dxg_res[rslot];
                memset(r, 0, sizeof(*r));
                r->used = 1; r->refcnt = 1;
                r->hDevice = params->hDevice;
                r->hResource = rep->hResource;
                r->num_allocs = n < rep->num_allocs ? n : rep->num_allocs;
                if (params->pPrivateRuntimeData && params->PrivateRuntimeDataSize) {
                    r->runtime_data = dxg_heap_alloc(params->PrivateRuntimeDataSize);
                    if (r->runtime_data) {
                        memcpy(r->runtime_data, params->pPrivateRuntimeData, params->PrivateRuntimeDataSize);
                        r->runtime_size = params->PrivateRuntimeDataSize;
                    }
                }
                if (params->pPrivateDriverData && params->PrivateDriverDataSize) {
                    r->res_priv_data = dxg_heap_alloc(params->PrivateDriverDataSize);
                    if (r->res_priv_data) {
                        memcpy(r->res_priv_data, params->pPrivateDriverData, params->PrivateDriverDataSize);
                        r->res_priv_size = params->PrivateDriverDataSize;
                    }
                }
                for (UINT i = 0; i < r->num_allocs; i++) {
                    void *pdata = is_v2 ? params->pAllocationInfo2[i].pPrivateDriverData : params->pAllocationInfo[i].pPrivateDriverData;
                    UINT psize = is_v2 ? params->pAllocationInfo2[i].PrivateDriverDataSize : params->pAllocationInfo[i].PrivateDriverDataSize;
                    r->hAlloc[i] = rep->hAlloc[i];
                    if (pdata && psize) {
                        r->alloc_priv_data[i] = dxg_heap_alloc(psize);
                        if (r->alloc_priv_data[i]) {
                            memcpy(r->alloc_priv_data[i], pdata, psize);
                            r->alloc_priv_size[i] = psize;
                        }
                    }
                }
            }
        }
        dxg_tbl_unlock();
        for (UINT i = 0; i < n && i < rep->num_allocs; i++) {     /* allocations over memory the program already has */
            const void *sm = is_v2 ? params->pAllocationInfo2[i].pSystemMem : params->pAllocationInfo[i].pSystemMem;
            /* The flag of D3DKMT_CREATEALLOCATION is not what tells it: Intel's driver passes the memory with
               flags 0 (the property is in its private data, the kernel driver answers ExistingSysMem). */
            if (sm && !params->Flags.ExistingSection)
                dxg_alloc_adopt_sysmem(rep->hAlloc[i], (void *)sm);
            else if (sm) {
                static int told;
                if (told++ < 8) {
                    char l2[160];
                    _snprintf(l2, sizeof(l2), "[DXGHOST] allocation 0x%x: memory / section value %p given without the existing-memory flag (flags 0x%x)\n",
                              rep->hAlloc[i], sm, *(const UINT *)&params->Flags);
                    dxg_log(l2);
                }
            }
        }
    }
    {
        static int logged;
        if (logged++ < 25 || *status) {
            char line[128];
            _snprintf(line, sizeof(line), "[DXGHOST] CreateAllocation%s(dev 0x%x, n=%u): 0x%08x -> h=0x%x\n",
                      is_v2 ? "2" : "", params->hDevice, n, (unsigned)*status,
                      !*status ? (is_v2 ? params->pAllocationInfo2[0].hAllocation : params->pAllocationInfo[0].hAllocation) : 0);
            dxg_log(line);
        }
    }
    dxg_heap_free(rq); dxg_heap_free(rp);
    return 1;
}

int myos_dxg_destroy_allocation(const D3DKMT_DESTROYALLOCATION2 *params, NTSTATUS *status)
{
    kmt_req_t *rq;
    kmt_rep_t *rp;
    UINT cnt;
    if (!params || !dxg_is_dev(params->hDevice)) return 0;
    dxg_tbl_lock();
    if (params->hResource && dxg_is_res(params->hResource)) {
        int rslot = dxg_res_find(params->hResource);
        if (rslot >= 0) {
            if (dxg_res[rslot].refcnt > 1) {
                dxg_res[rslot].refcnt--;
                dxg_tbl_unlock();
                *status = STATUS_SUCCESS;
                return 1;
            }
            for (UINT i = 0; i < dxg_res[rslot].num_allocs; i++) {
                int s = dxg_alloc_find(dxg_res[rslot].hAlloc[i]);
                if (s >= 0) {
                    dxg_alloc_unmap_locked(&dxg_allocs[s]);
                    memset(&dxg_allocs[s], 0, sizeof(dxg_allocs[s]));
                }
            }
            dxg_res_free_slot(rslot);
        }
    }
    cnt = params->AllocationCount;
    if (cnt > 64) cnt = 64;
    for (UINT i = 0; i < cnt && params->phAllocationList; i++) {
        int s = dxg_alloc_find(params->phAllocationList[i]);
        if (s >= 0) {
            dxg_alloc_unmap_locked(&dxg_allocs[s]);
            memset(&dxg_allocs[s], 0, sizeof(dxg_allocs[s]));
        }
    }
    dxg_slab_prune_unused_locked();
    dxg_tbl_unlock();
    rq = dxg_heap_alloc(KMT_REQ_HEAD + cnt * sizeof(UINT) + 16);
    rp = dxg_heap_alloc(sizeof(*rp));
    if (!rq || !rp) { if (rq) dxg_heap_free(rq); if (rp) dxg_heap_free(rp); *status = STATUS_NO_MEMORY; return 1; }
    memset(rq, 0, KMT_REQ_HEAD);
    rq->op = KMT_OP_DESTROY_ALLOCATION;
    rq->handle = params->hDevice;
    rq->handle2 = params->hResource;
    rq->type = cnt;
    rq->size = cnt * sizeof(UINT);
    if (cnt && params->phAllocationList) memcpy(rq->data, params->phAllocationList, rq->size);
    *status = dxg_call(rq, rp);
    dxg_heap_free(rq); dxg_heap_free(rp);
    return 1;
}

/* Shared resources via NT handle / global handle (used by Intel OpenGL ICD ig11icd64.dll) */
static int dxg_share_find(HANDLE hNt)
{
    for (UINT i = 0; i < dxg_shares_cap; i++)
        if (dxg_shares[i].used && dxg_shares[i].nt_handle == hNt) return (int)i;
    return -1;
}

int myos_dxg_share_objects(UINT count, const D3DKMT_HANDLE *handles, OBJECT_ATTRIBUTES *attr,
                           UINT access, HANDLE *handle, NTSTATUS *status)
{
    HANDLE ev = NULL;
    NTSTATUS st;
    int slot = -1;
    (void)attr; (void)access;
    if (!count || !handles || !handle) return 0;
    if (!dxg_is_res(handles[0]) && !dxg_is_sync(handles[0])) return 0;
    st = NtCreateEvent(&ev, EVENT_ALL_ACCESS, NULL, NotificationEvent, FALSE);
    if (st || !ev) { *status = st ? st : STATUS_INSUFFICIENT_RESOURCES; return 1; }
    dxg_tbl_lock();
    for (UINT i = 0; i < dxg_shares_cap; i++)
        if (dxg_shares[i].used && dxg_shares[i].nt_handle == ev) { slot = (int)i; break; }
    if (slot < 0)
        for (UINT i = 0; i < dxg_shares_cap; i++) if (!dxg_shares[i].used) { slot = (int)i; break; }
    if (slot < 0) {
        UINT old = dxg_shares_cap;
        if (dxg_grow_table((void **)&dxg_shares, &dxg_shares_cap, sizeof(dxg_share_t), 128)) slot = (int)old;
        else { dxg_tbl_unlock(); NtClose(ev); *status = STATUS_INSUFFICIENT_RESOURCES; return 1; }
    }
    dxg_shares[slot].used = 1;
    dxg_shares[slot].nt_handle = ev;
    dxg_shares[slot].hResource = handles[0];
    dxg_tbl_unlock();
    *handle = ev;
    *status = STATUS_SUCCESS;
    {
        static int logged;
        if (logged++ < 12) {
            char line[128];
            _snprintf(line, sizeof(line), "[DXGHOST] ShareObjects(h=0x%x) -> nt=%p\n", handles[0], ev);
            dxg_log(line);
        }
    }
    return 1;
}

static NTSTATUS dxg_fill_query_res(int rslot, void *pRuntime, UINT *pRuntimeSz,
                                   UINT *pTotalPrivSz, UINT *pResPrivSz, UINT *pNumAllocs)
{
    dxg_res_t *r = &dxg_res[rslot];
    UINT total = 0;
    for (UINT i = 0; i < r->num_allocs; i++) total += r->alloc_priv_size[i];
    if (pRuntime && r->runtime_data && r->runtime_size && *pRuntimeSz >= r->runtime_size)
        memcpy(pRuntime, r->runtime_data, r->runtime_size);
    *pRuntimeSz = r->runtime_size;
    *pTotalPrivSz = total;
    *pResPrivSz = r->res_priv_size;
    *pNumAllocs = r->num_allocs;
    return STATUS_SUCCESS;
}

int myos_dxg_query_resource_info_nt(D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE *params, NTSTATUS *status)
{
    int sh, rs;
    if (!params || !dxg_is_dev(params->hDevice)) return 0;
    dxg_tbl_lock();
    sh = dxg_share_find(params->hNtHandle);
    if (sh < 0) { dxg_tbl_unlock(); return 0; }
    rs = dxg_res_find(dxg_shares[sh].hResource);
    if (rs < 0) { dxg_tbl_unlock(); *status = STATUS_INVALID_HANDLE; return 1; }
    *status = dxg_fill_query_res(rs, params->pPrivateRuntimeData, &params->PrivateRuntimeDataSize,
                                 &params->TotalPrivateDriverDataSize, &params->ResourcePrivateDriverDataSize,
                                 &params->NumAllocations);
    dxg_tbl_unlock();
    return 1;
}

int myos_dxg_open_resource_nt(D3DKMT_OPENRESOURCEFROMNTHANDLE *params, NTSTATUS *status)
{
    int sh, rs;
    dxg_res_t *r;
    UINT off = 0, log_res = 0, log_a0 = 0;
    if (!params || !dxg_is_dev(params->hDevice)) return 0;
    dxg_tbl_lock();
    sh = dxg_share_find(params->hNtHandle);
    if (sh < 0) { dxg_tbl_unlock(); return 0; }
    rs = dxg_res_find(dxg_shares[sh].hResource);
    if (rs < 0) { dxg_tbl_unlock(); *status = STATUS_INVALID_HANDLE; return 1; }
    r = &dxg_res[rs];
    if (params->pPrivateRuntimeData && r->runtime_data && r->runtime_size) {
        UINT n = params->PrivateRuntimeDataSize < r->runtime_size ? params->PrivateRuntimeDataSize : r->runtime_size;
        memcpy(params->pPrivateRuntimeData, r->runtime_data, n);
    }
    if (params->pResourcePrivateDriverData && r->res_priv_data && r->res_priv_size) {
        UINT n = params->ResourcePrivateDriverDataSize < r->res_priv_size ? params->ResourcePrivateDriverDataSize : r->res_priv_size;
        memcpy(params->pResourcePrivateDriverData, r->res_priv_data, n);
    }
    for (UINT i = 0; i < r->num_allocs && i < params->NumAllocations && params->pOpenAllocationInfo2; i++) {
        memset(&params->pOpenAllocationInfo2[i], 0, sizeof(params->pOpenAllocationInfo2[i]));
        params->pOpenAllocationInfo2[i].hAllocation = r->hAlloc[i];
        if (r->alloc_priv_data[i] && r->alloc_priv_size[i] &&
            params->pTotalPrivateDriverDataBuffer && off + r->alloc_priv_size[i] <= params->TotalPrivateDriverDataBufferSize) {
            BYTE *dst = (BYTE *)params->pTotalPrivateDriverDataBuffer + off;
            memcpy(dst, r->alloc_priv_data[i], r->alloc_priv_size[i]);
            params->pOpenAllocationInfo2[i].pPrivateDriverData = dst;
            params->pOpenAllocationInfo2[i].PrivateDriverDataSize = r->alloc_priv_size[i];
            off += r->alloc_priv_size[i];
        }
    }
    r->refcnt++;
    params->hResource = r->hResource;
    log_res = r->hResource;
    log_a0 = r->hAlloc[0];
    dxg_tbl_unlock();
    params->hKeyedMutex = 0;
    params->hSyncObject = 0;
    *status = STATUS_SUCCESS;
    {
        static int logged;
        if (logged++ < 12) {
            char line[128];
            _snprintf(line, sizeof(line), "[DXGHOST] OpenResourceFromNtHandle(nt=%p) -> res=0x%x alloc0=0x%x priv=%u\n",
                      params->hNtHandle, log_res, log_a0, off);
            dxg_log(line);
        }
    }
    return 1;
}

int myos_dxg_query_resource_info(D3DKMT_QUERYRESOURCEINFO *params, NTSTATUS *status)
{
    int rs;
    if (!params || !dxg_is_dev(params->hDevice) || !dxg_is_res(params->hGlobalShare)) return 0;
    dxg_tbl_lock();
    rs = dxg_res_find(params->hGlobalShare);
    if (rs < 0) { dxg_tbl_unlock(); *status = STATUS_INVALID_HANDLE; return 1; }
    *status = dxg_fill_query_res(rs, params->pPrivateRuntimeData, &params->PrivateRuntimeDataSize,
                                 &params->TotalPrivateDriverDataSize, &params->ResourcePrivateDriverDataSize,
                                 &params->NumAllocations);
    dxg_tbl_unlock();
    return 1;
}

int myos_dxg_open_resource(D3DKMT_OPENRESOURCE *params, int is_v2, NTSTATUS *status)
{
    int rs;
    dxg_res_t *r;
    UINT off = 0;
    if (!params || !dxg_is_dev(params->hDevice) || !dxg_is_res(params->hGlobalShare)) return 0;
    dxg_tbl_lock();
    rs = dxg_res_find(params->hGlobalShare);
    if (rs < 0) { dxg_tbl_unlock(); *status = STATUS_INVALID_HANDLE; return 1; }
    r = &dxg_res[rs];
    if (params->pPrivateRuntimeData && r->runtime_data && r->runtime_size) {
        UINT n = params->PrivateRuntimeDataSize < r->runtime_size ? params->PrivateRuntimeDataSize : r->runtime_size;
        memcpy(params->pPrivateRuntimeData, r->runtime_data, n);
    }
    if (params->pResourcePrivateDriverData && r->res_priv_data && r->res_priv_size) {
        UINT n = params->ResourcePrivateDriverDataSize < r->res_priv_size ? params->ResourcePrivateDriverDataSize : r->res_priv_size;
        memcpy(params->pResourcePrivateDriverData, r->res_priv_data, n);
    }
    for (UINT i = 0; i < r->num_allocs && i < params->NumAllocations; i++) {
        void *dst = NULL;
        UINT sz = 0;
        if (r->alloc_priv_data[i] && r->alloc_priv_size[i] &&
            params->pTotalPrivateDriverDataBuffer && off + r->alloc_priv_size[i] <= params->TotalPrivateDriverDataBufferSize) {
            dst = (BYTE *)params->pTotalPrivateDriverDataBuffer + off;
            memcpy(dst, r->alloc_priv_data[i], r->alloc_priv_size[i]);
            sz = r->alloc_priv_size[i];
            off += sz;
        }
        if (is_v2 && params->pOpenAllocationInfo2) {
            memset(&params->pOpenAllocationInfo2[i], 0, sizeof(params->pOpenAllocationInfo2[i]));
            params->pOpenAllocationInfo2[i].hAllocation = r->hAlloc[i];
            params->pOpenAllocationInfo2[i].pPrivateDriverData = dst;
            params->pOpenAllocationInfo2[i].PrivateDriverDataSize = sz;
        } else if (!is_v2 && params->pOpenAllocationInfo) {
            memset(&params->pOpenAllocationInfo[i], 0, sizeof(params->pOpenAllocationInfo[i]));
            params->pOpenAllocationInfo[i].hAllocation = r->hAlloc[i];
            params->pOpenAllocationInfo[i].pPrivateDriverData = dst;
            params->pOpenAllocationInfo[i].PrivateDriverDataSize = sz;
        }
    }
    r->refcnt++;
    params->hResource = r->hResource;
    dxg_tbl_unlock();
    *status = STATUS_SUCCESS;
    return 1;
}

/* D3DKMTLock2 / D3DKMTUnlock2 */
typedef struct {
    D3DKMT_HANDLE hDevice;
    D3DKMT_HANDLE hAllocation;
    UINT Flags;
    UINT pad;
    void *pData;
} DXG_LOCK2;
typedef struct {
    D3DKMT_HANDLE hDevice;
    D3DKMT_HANDLE hAllocation;
} DXG_UNLOCK2;

static NTSTATUS dxg_open_named_section(UINT sec_id, HANDLE *out_sec)
{
    static const WCHAR hex[] = {'0','1','2','3','4','5','6','7','8','9','a','b','c','d','e','f'};
    static const WCHAR pfx[] = {'\\','B','a','s','e','N','a','m','e','d','O','b','j','e','c','t','s','\\','M','y','o','s','D','x','g','A','_',0};
    WCHAR wname[64];
    int pos = 0;
    UNICODE_STRING us;
    OBJECT_ATTRIBUTES oa;
    for (int i = 0; pfx[i]; i++) wname[pos++] = pfx[i];
    for (int sh = 28; sh >= 0; sh -= 4) wname[pos++] = hex[(sec_id >> sh) & 0xf];
    wname[pos] = 0;
    us.Buffer = wname; us.Length = (USHORT)(pos * sizeof(WCHAR)); us.MaximumLength = us.Length + sizeof(WCHAR);
    InitializeObjectAttributes(&oa, &us, OBJ_CASE_INSENSITIVE, NULL, NULL);
    return NtOpenSection(out_sec, SECTION_MAP_READ | SECTION_MAP_WRITE, &oa);
}

static NTSTATUS dxg_alloc_lock_cpu_va(UINT handle, int track_lock, void **out_va)
{
    UINT sec_id = 0, sec_off = 0;
    ULONGLONG alloc_size = 0;
    void *existing = NULL;
    HANDLE cached_slab_sec = NULL;
    int s, is_slab, map_whole;
    int wow64 = dxg_views_short();
    ULONG map_type = wow64 ? MEM_TOP_DOWN : 0;
    dxg_tbl_lock();
    s = dxg_alloc_find(handle);
    if (s < 0) { dxg_tbl_unlock(); return STATUS_INVALID_HANDLE; }
    sec_id = dxg_allocs[s].sec_id;
    sec_off = dxg_allocs[s].sec_off;
    alloc_size = dxg_allocs[s].size;
    if (!sec_id) {
        static int vram_lock_logged;
        dxg_tbl_unlock();
        if (vram_lock_logged++ < 8) {
            char line[128];
            _snprintf(line, sizeof(line), "[DXGHOST] Lock2 on non-CpuVisible VRAM alloc 0x%x (sz 0x%llx)\n",
                      handle, (unsigned long long)alloc_size);
            dxg_log(line);
        }
        return STATUS_INVALID_PARAMETER;
    }
    is_slab = (sec_off & KMT_SEC_OFF_SLAB_BIT) != 0;
    /* 64-bit: always map whole slab (128 TB VA).
     * 32-bit WoW64: map whole for 2 MB small-buffer slabs (WHOLE_BIT: 2000 tiny buffers -> ~12 views = 24 MB),
     * map exact 64 KB-aligned slice (delta==0) + unmap on Unlock for 8 MB medium-texture slabs (avoids pinning 8 MB). */
    map_whole = is_slab && (!wow64 || (sec_off & KMT_SEC_OFF_WHOLE_BIT) != 0);
    if (map_whole) {
        int k = dxg_slab_find_locked(sec_id);
        if (k >= 0 && dxg_slabs[k].base) {
            dxg_slabs[k].lru = ++dxg_slab_lru;
            if (track_lock) {
                dxg_allocs[s].lock_cnt++;
                dxg_slabs[k].lock_cnt++;
            }
            existing = (BYTE *)dxg_slabs[k].base + (sec_off & KMT_SEC_OFF_MASK);
        } else if (wow64) {
            while (dxg_slab_mapped_cnt >= DXG_WOW64_MAX_MAPPED_SLABS)
                if (!dxg_slab_evict_one_locked(sec_id)) break;
        }
    } else if (dxg_allocs[s].cpu_va) {
        existing = dxg_allocs[s].cpu_va;
        if (track_lock) dxg_allocs[s].lock_cnt++;
    } else if (is_slab) {
        int k = dxg_slab_find_locked(sec_id);
        if (k >= 0 && dxg_slabs[k].sec) cached_slab_sec = dxg_slabs[k].sec;
    }
    dxg_tbl_unlock();
    if (existing) { *out_va = existing; return STATUS_SUCCESS; }

    /* 32-bit WoW64 exact 64 KB-aligned slice path for medium textures (> 64 KB .. <= 4 MB), packed TOP-DOWN */
    if (is_slab && !map_whole) {
map_slice_fallback:
        HANDLE sec = cached_slab_sec;
        int opened_new = 0;
        NTSTATUS st;
        if (!sec) {
            st = dxg_open_named_section(sec_id, &sec);
            if (st) {
                char line[128];
                _snprintf(line, sizeof(line), "[DXGHOST] map_cpu(alloc 0x%x): NtOpenSection(sec %u) failed 0x%08x\n",
                          handle, sec_id, (unsigned)st);
                dxg_log(line);
                return st;
            }
            dxg_tbl_lock();
            int k = dxg_slab_find_locked(sec_id);
            if (k >= 0 && dxg_slabs[k].sec) {
                HANDLE keep = dxg_slabs[k].sec;
                dxg_tbl_unlock();
                NtClose(sec);
                sec = keep;
            } else {
                int sl = -1;
                for (UINT i = 0; i < dxg_slabs_cap; i++) if (!dxg_slabs[i].used) { sl = (int)i; break; }
                if (sl < 0) {
                    UINT old = dxg_slabs_cap;
                    if (dxg_grow_table((void **)&dxg_slabs, &dxg_slabs_cap, sizeof(dxg_slab_t), 16)) sl = (int)old;
                }
                if (sl >= 0) {
                    dxg_slabs[sl].used = 1;
                    dxg_slabs[sl].sec_id = sec_id;
                    dxg_slabs[sl].sec = sec;
                    dxg_slabs[sl].base = NULL;
                    dxg_slabs[sl].lock_cnt = 0;
                    dxg_slabs[sl].lru = ++dxg_slab_lru;
                } else {
                    opened_new = 1;
                }
                dxg_tbl_unlock();
            }
        }
        UINT byte_off = sec_off & KMT_SEC_OFF_MASK;
        UINT delta = byte_off & 0xFFFFu;
        LARGE_INTEGER soff;
        soff.QuadPart = (LONGLONG)(byte_off & ~0xFFFFu);
        void *view = NULL;
        SIZE_T vsize = (SIZE_T)(delta + alloc_size);
        st = NtMapViewOfSection(sec, (HANDLE)(LONG_PTR)-1, &view, dxg_map_zero_bits(), 0, &soff, &vsize, ViewShare, map_type, PAGE_READWRITE);
        if (st || !view) {
            int evicted = 0;
            dxg_tbl_lock();
            while (dxg_slab_evict_one_locked(sec_id)) evicted++;
            dxg_tbl_unlock();
            if (evicted) {
                view = NULL; vsize = (SIZE_T)(delta + alloc_size);
                st = NtMapViewOfSection(sec, (HANDLE)(LONG_PTR)-1, &view, dxg_map_zero_bits(), 0, &soff, &vsize, ViewShare, map_type, PAGE_READWRITE);
            }
        }
        if (st || !view) {
            char line[160];
            _snprintf(line, sizeof(line), "[DXGHOST] map_cpu_slice(alloc 0x%x, sec %u, off 0x%x, sz 0x%llx): 0x%08x\n",
                      handle, sec_id, byte_off, (unsigned long long)alloc_size, (unsigned)st);
            dxg_log(line);
            if (opened_new) NtClose(sec);
            return st ? st : STATUS_NO_MEMORY;
        }
        dxg_tbl_lock();
        s = dxg_alloc_find(handle);
        if (s < 0) {
            dxg_tbl_unlock();
            NtUnmapViewOfSection((HANDLE)(LONG_PTR)-1, view);
            if (opened_new) NtClose(sec);
            return STATUS_INVALID_HANDLE;
        }
        if (dxg_allocs[s].cpu_va) {
            void *already = dxg_allocs[s].cpu_va;
            if (track_lock) dxg_allocs[s].lock_cnt++;
            dxg_tbl_unlock();
            NtUnmapViewOfSection((HANDLE)(LONG_PTR)-1, view);
            if (opened_new) NtClose(sec);
            *out_va = already;
            return STATUS_SUCCESS;
        }
        dxg_allocs[s].map_base = view;
        dxg_allocs[s].cpu_va = (BYTE *)view + delta;
        dxg_allocs[s].sec = opened_new ? sec : NULL;
        if (track_lock) dxg_allocs[s].lock_cnt++;
        *out_va = dxg_allocs[s].cpu_va;
        dxg_tbl_unlock();
        return STATUS_SUCCESS;
    }

    {
        HANDLE sec = NULL;
        void *view = NULL;
        SIZE_T vsize = 0;
        NTSTATUS st = dxg_open_named_section(sec_id, &sec);
        if (st) {
            char line[128];
            _snprintf(line, sizeof(line), "[DXGHOST] map_cpu(alloc 0x%x): NtOpenSection(sec %u) failed 0x%08x\n",
                      handle, sec_id, (unsigned)st);
            dxg_log(line);
            return st;
        }
        st = NtMapViewOfSection(sec, (HANDLE)(LONG_PTR)-1, &view, dxg_map_zero_bits(), 0, NULL, &vsize, ViewShare, map_type, PAGE_READWRITE);
        if ((st || !view) && wow64) {
            int evicted = 0;
            dxg_tbl_lock();
            while (dxg_slab_evict_one_locked(sec_id)) evicted++;
            dxg_tbl_unlock();
            if (evicted) {
                view = NULL; vsize = 0;
                st = NtMapViewOfSection(sec, (HANDLE)(LONG_PTR)-1, &view, dxg_map_zero_bits(), 0, NULL, &vsize, ViewShare, map_type, PAGE_READWRITE);
            }
            if (st || !view) {
                /* 32-bit WoW64 fallback: if no contiguous 512 KB/2 MB hole exists for the whole slab,
                 * fall back to mapping just this allocation's exact 64 KB-aligned slice instead of failing. */
                if (is_slab && map_whole) {
                    NtClose(sec);
                    dxg_tbl_lock();
                    int fk = dxg_slab_find_locked(sec_id);
                    cached_slab_sec = (fk >= 0 && dxg_slabs[fk].sec) ? dxg_slabs[fk].sec : NULL;
                    dxg_tbl_unlock();
                    map_whole = 0;
                    goto map_slice_fallback;
                }
                char line[160];
                _snprintf(line, sizeof(line), "[DXGHOST] map_cpu(alloc 0x%x, sec %u, sz 0x%llx): MapView failed 0x%08x (evicted=%d, mapped=%u)\n",
                          handle, sec_id, (unsigned long long)alloc_size, (unsigned)st, evicted, dxg_slab_mapped_cnt);
                dxg_log(line);
            }
        }
        if (st || !view) {
            NtClose(sec);
            return st ? st : STATUS_NO_MEMORY;
        }
        dxg_tbl_lock();
        s = dxg_alloc_find(handle);
        if (s < 0) {
            dxg_tbl_unlock();
            NtUnmapViewOfSection((HANDLE)(LONG_PTR)-1, view);
            NtClose(sec);
            return STATUS_INVALID_HANDLE;
        }
        if (map_whole) {
            int k = dxg_slab_find_locked(sec_id);
            void *slab_base = view;
            int drop_dup = 0;
            if (k >= 0 && dxg_slabs[k].base) {
                slab_base = dxg_slabs[k].base;
                dxg_slabs[k].lru = ++dxg_slab_lru;
                if (track_lock) {
                    dxg_allocs[s].lock_cnt++;
                    dxg_slabs[k].lock_cnt++;
                }
                drop_dup = 1;
            } else {
                int sl = -1;
                for (UINT i = 0; i < dxg_slabs_cap; i++) if (!dxg_slabs[i].used) { sl = (int)i; break; }
                if (sl < 0) {
                    UINT old = dxg_slabs_cap;
                    if (dxg_grow_table((void **)&dxg_slabs, &dxg_slabs_cap, sizeof(dxg_slab_t), 16)) sl = (int)old;
                }
                if (sl < 0) {
                    dxg_tbl_unlock();
                    NtUnmapViewOfSection((HANDLE)(LONG_PTR)-1, view);
                    NtClose(sec);
                    return STATUS_NO_MEMORY;
                }
                dxg_slabs[sl].used = 1;
                dxg_slabs[sl].sec_id = sec_id;
                dxg_slabs[sl].lock_cnt = track_lock ? 1u : 0u;
                dxg_slabs[sl].lru = ++dxg_slab_lru;
                dxg_slabs[sl].sec = sec;
                dxg_slabs[sl].base = view;
                dxg_slab_mapped_cnt++;
                if (track_lock) dxg_allocs[s].lock_cnt++;
            }
            *out_va = (BYTE *)slab_base + (sec_off & KMT_SEC_OFF_MASK);
            dxg_tbl_unlock();
            if (drop_dup) {
                NtUnmapViewOfSection((HANDLE)(LONG_PTR)-1, view);
                NtClose(sec);
            }
            return STATUS_SUCCESS;
        }
        if (dxg_allocs[s].cpu_va) {
            void *already = dxg_allocs[s].cpu_va;
            if (track_lock) dxg_allocs[s].lock_cnt++;
            dxg_tbl_unlock();
            NtUnmapViewOfSection((HANDLE)(LONG_PTR)-1, view);
            NtClose(sec);
            *out_va = already;
            return STATUS_SUCCESS;
        }
        dxg_allocs[s].sec = sec;
        dxg_allocs[s].map_base = view;
        dxg_allocs[s].cpu_va = view;
        if (track_lock) dxg_allocs[s].lock_cnt++;
        dxg_tbl_unlock();
        *out_va = view;
    }
    return STATUS_SUCCESS;
}

static void dxg_alloc_unlock_cpu_va(UINT handle)
{
    int wow64 = dxg_views_short();
    void *unmap_va = NULL;
    HANDLE close_sec = NULL;
    dxg_tbl_lock();
    int s = dxg_alloc_find(handle);
    if (s >= 0 && dxg_allocs[s].lock_cnt > 0) {
        int is_slab = (dxg_allocs[s].sec_off & KMT_SEC_OFF_SLAB_BIT) != 0;
        int map_whole = is_slab && (!wow64 || (dxg_allocs[s].sec_off & KMT_SEC_OFF_WHOLE_BIT) != 0);
        dxg_allocs[s].lock_cnt--;
        if (dxg_allocs[s].map_base) {
            /* Per-allocation view (medium slice, >4 MB alloc, or WoW64 small-slab slice fallback) */
            if (wow64 && dxg_allocs[s].lock_cnt == 0) {
                unmap_va = dxg_allocs[s].map_base;
                close_sec = dxg_allocs[s].sec;
                dxg_allocs[s].map_base = NULL;
                dxg_allocs[s].cpu_va = NULL;
                dxg_allocs[s].sec = NULL;
            }
        } else if (map_whole) {
            int k = dxg_slab_find_locked(dxg_allocs[s].sec_id);
            if (k >= 0 && dxg_slabs[k].lock_cnt > 0) dxg_slabs[k].lock_cnt--;
            if (wow64 && dxg_slab_mapped_cnt > DXG_WOW64_MAX_MAPPED_SLABS)
                dxg_slab_evict_one_locked(0);
        } else if (wow64 && dxg_allocs[s].lock_cnt == 0 && dxg_allocs[s].cpu_va) {
            unmap_va = dxg_allocs[s].cpu_va;
            close_sec = dxg_allocs[s].sec;
            dxg_allocs[s].cpu_va = NULL;
            dxg_allocs[s].sec = NULL;
        }
    }
    dxg_tbl_unlock();
    if (unmap_va) NtUnmapViewOfSection((HANDLE)(LONG_PTR)-1, unmap_va);
    if (close_sec) NtClose(close_sec);
}

NTSTATUS WINAPI NtGdiDdDDILock2( void *arg )
{
    DXG_LOCK2 *p = arg;
    void *va = NULL;
    NTSTATUS st;
    if (!p || !dxg_is_dev(p->hDevice) || !dxg_is_alloc(p->hAllocation)) return STATUS_INVALID_PARAMETER;
    st = dxg_alloc_lock_cpu_va(p->hAllocation, 1, &va);
    if (st) return st;
    p->pData = va;
    {
        static int logged;
        if (logged++ < 20) {
            char line[128];
            _snprintf(line, sizeof(line), "[DXGHOST] Lock2(alloc 0x%x) -> %p\n", p->hAllocation, p->pData);
            dxg_log(line);
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtGdiDdDDIUnlock2( void *arg )
{
    DXG_UNLOCK2 *p = arg;
    if (!p || !dxg_is_dev(p->hDevice)) return STATUS_INVALID_PARAMETER;
    if (dxg_is_alloc(p->hAllocation)) dxg_alloc_unlock_cpu_va(p->hAllocation);
    return STATUS_SUCCESS;
}

/* D3DKMTMakeResident / D3DKMTEvict */
typedef struct {
    D3DKMT_HANDLE hPagingQueue;
    UINT NumAllocations;
    const D3DKMT_HANDLE *AllocationList;
    const UINT *PriorityList;
    UINT Flags;
    UINT pad;
    UINT64 PagingFenceValue;
    UINT64 NumBytesToTrim;
} DXG_MAKERESIDENT;
typedef struct {
    D3DKMT_HANDLE hDevice;
    UINT NumAllocations;
    const D3DKMT_HANDLE *AllocationList;
    UINT Flags;
    UINT pad;
    UINT64 NumBytesToTrim;
} DXG_EVICT;

NTSTATUS WINAPI NtGdiDdDDIMakeResident( void *arg )
{
    DXG_MAKERESIDENT *p = arg;
    if (!p || !dxg_is_pq(p->hPagingQueue)) return STATUS_INVALID_PARAMETER;
    /* backing pages are pinned in RAM at creation time */
    p->PagingFenceValue = dxg_bump_pq_fence(p->hPagingQueue);
    p->NumBytesToTrim = 0;
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtGdiDdDDIEvict( void *arg )
{
    DXG_EVICT *p = arg;
    if (!p || !dxg_is_dev(p->hDevice)) return STATUS_INVALID_PARAMETER;
    p->NumBytesToTrim = 0;
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtGdiDdDDISetAllocationPriority( void *arg )
{
    return arg ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

/* GPU Virtual Address: Reserve / Free / Map / Update */
typedef struct {
    D3DKMT_HANDLE hPagingQueueOrAdapter;
    UINT pad0;
    UINT64 BaseAddress;
    UINT64 MinimumAddress;
    UINT64 MaximumAddress;
    UINT64 Size;
    UINT ReservationType;
    UINT pad1;
    UINT64 DriverProtection;
    UINT64 VirtualAddress;
    UINT64 PagingFenceValue;
} DXG_RESERVEGPUVA;

typedef struct {
    D3DKMT_HANDLE hAdapter;
    UINT pad0;
    UINT64 BaseAddress;
    UINT64 Size;
} DXG_FREEGPUVA;

typedef struct {
    D3DKMT_HANDLE hPagingQueue;
    UINT pad0;
    UINT64 BaseAddress;
    UINT64 MinimumAddress;
    UINT64 MaximumAddress;
    D3DKMT_HANDLE hAllocation;
    UINT pad1;
    UINT64 OffsetInPages;
    UINT64 SizeInPages;
    UINT64 Protection;
    UINT64 DriverProtection;
    UINT Reserved0;
    UINT pad2;
    UINT64 Reserved1;
    UINT64 VirtualAddress;
    UINT64 PagingFenceValue;
} DXG_MAPGPUVA;

typedef struct {
    UINT OperationType;
    UINT pad0;
    union {
        struct { UINT64 BaseAddress, SizeInBytes; D3DKMT_HANDLE hAllocation; UINT pad; UINT64 AllocOff, AllocSize, Protection, DrvProt; } Map;
        struct { UINT64 BaseAddress, SizeInBytes, Protection; } Unmap;
        struct { UINT64 Src, Size, Dst; } Copy;
    };
} DXG_UPDATEVA_OP;

typedef struct {
    D3DKMT_HANDLE hDevice;
    D3DKMT_HANDLE hContext;
    D3DKMT_HANDLE hFenceObject;
    UINT NumOperations;
    const DXG_UPDATEVA_OP *Operations;
    UINT Reserved0;
    UINT pad0;
    UINT64 Reserved1;
    UINT64 FenceValue;
    UINT Flags;
    UINT pad1;
} DXG_UPDATEGPUVA;

NTSTATUS WINAPI NtGdiDdDDIReserveGpuVirtualAddress( void *arg )
{
    DXG_RESERVEGPUVA *p = arg;
    unsigned char rq_buf[KMT_REQ_HEAD + sizeof(kmt_va_req_t)];
    unsigned char rp_buf[KMT_REP_HEAD];
    kmt_req_t *rq = (kmt_req_t *)rq_buf;
    kmt_rep_t *rp = (kmt_rep_t *)rp_buf;
    kmt_va_req_t *vr;
    NTSTATUS st;
    if (!p) return STATUS_INVALID_PARAMETER;
    memset(rq_buf, 0, sizeof(rq_buf));
    rq->op = KMT_OP_RESERVE_GPUVA;
    rq->flags = dxg_is_wow64() ? KMT_QAI_WOW64_BIT : 0;      /* the host treats a 32-bit program's zero range specially */
    rq->handle = dxg_is_pq(p->hPagingQueueOrAdapter) ? dxg_pq_device(p->hPagingQueueOrAdapter) : 0;
    rq->handle2 = (ULONG_PTR)NtCurrentTeb()->ClientId.UniqueProcess;
    rq->size = sizeof(kmt_va_req_t);
    vr = (kmt_va_req_t *)rq->data;
    vr->base = p->BaseAddress; vr->min_va = p->MinimumAddress; vr->max_va = p->MaximumAddress;
    vr->size = p->Size; vr->res_type = p->ReservationType; vr->drv_prot = p->DriverProtection;
    st = dxg_call_ex(rq_buf, sizeof(rq_buf), rp_buf, sizeof(rp_buf));
    if (!st) {
        p->VirtualAddress = rp->u.raw[0];
        p->PagingFenceValue = dxg_is_pq(p->hPagingQueueOrAdapter) ? dxg_bump_pq_fence(p->hPagingQueueOrAdapter) : 0;
    } else {
        char line[128];
        _snprintf(line, sizeof(line), "[DXGHOST] ReserveGpuVA(base 0x%llx sz 0x%llx): 0x%08x\n",
                  (unsigned long long)p->BaseAddress, (unsigned long long)p->Size, (unsigned)st);
        dxg_log(line);
    }
    return st;
}

NTSTATUS WINAPI NtGdiDdDDIFreeGpuVirtualAddress( void *arg )
{
    DXG_FREEGPUVA *p = arg;
    unsigned char rq_buf[KMT_REQ_HEAD + sizeof(kmt_va_req_t)];
    unsigned char rp_buf[KMT_REP_HEAD];
    kmt_req_t *rq = (kmt_req_t *)rq_buf;
    kmt_va_req_t *vr;
    if (!p || p->hAdapter != DXG_ADAPTER_HANDLE) return STATUS_INVALID_PARAMETER;
    memset(rq_buf, 0, sizeof(rq_buf));
    rq->op = KMT_OP_FREE_GPUVA;
    rq->handle = 0;
    rq->handle2 = (ULONG_PTR)NtCurrentTeb()->ClientId.UniqueProcess;
    rq->size = sizeof(kmt_va_req_t);
    vr = (kmt_va_req_t *)rq->data;
    vr->base = p->BaseAddress; vr->size = p->Size;
    return dxg_call_ex(rq_buf, sizeof(rq_buf), rp_buf, sizeof(rp_buf));
}

NTSTATUS WINAPI NtGdiDdDDIMapGpuVirtualAddress( void *arg )
{
    DXG_MAPGPUVA *p = arg;
    unsigned char rq_buf[KMT_REQ_HEAD + sizeof(kmt_va_req_t)];
    unsigned char rp_buf[KMT_REP_HEAD];
    kmt_req_t *rq = (kmt_req_t *)rq_buf;
    kmt_rep_t *rp = (kmt_rep_t *)rp_buf;
    kmt_va_req_t *vr;
    NTSTATUS st;
    if (!p || !dxg_is_pq(p->hPagingQueue) || !dxg_is_alloc(p->hAllocation)) return STATUS_INVALID_PARAMETER;
    memset(rq_buf, 0, sizeof(rq_buf));
    rq->op = KMT_OP_MAP_GPUVA;
    rq->handle = dxg_pq_device(p->hPagingQueue);
    rq->handle2 = p->hAllocation;
    rq->size = sizeof(kmt_va_req_t);
    vr = (kmt_va_req_t *)rq->data;
    vr->base = p->BaseAddress; vr->min_va = p->MinimumAddress; vr->max_va = p->MaximumAddress;
    vr->off_pages = p->OffsetInPages; vr->size = p->SizeInPages;
    vr->prot = p->Protection; vr->drv_prot = p->DriverProtection;
    st = dxg_call_ex(rq_buf, sizeof(rq_buf), rp_buf, sizeof(rp_buf));
    if (!st) {
        p->VirtualAddress = rp->u.raw[0];
        p->PagingFenceValue = dxg_bump_pq_fence(p->hPagingQueue);
    } else {
        char line[128];
        _snprintf(line, sizeof(line), "[DXGHOST] MapGpuVA(alloc 0x%x base 0x%llx): 0x%08x\n",
                  p->hAllocation, (unsigned long long)p->BaseAddress, (unsigned)st);
        dxg_log(line);
    }
    return st;
}

NTSTATUS WINAPI NtGdiDdDDIUpdateGpuVirtualAddress( void *arg )
{
    DXG_UPDATEGPUVA *p = arg;
    unsigned char rq_buf[KMT_REQ_HEAD + sizeof(kmt_va_req_t)];
    unsigned char rp_buf[KMT_REP_HEAD];
    kmt_req_t *rq = (kmt_req_t *)rq_buf;
    NTSTATUS st = STATUS_SUCCESS;
    if (!p || !dxg_is_dev(p->hDevice)) return STATUS_INVALID_PARAMETER;
    for (UINT i = 0; i < p->NumOperations && p->Operations && !st; i++) {
        const DXG_UPDATEVA_OP *op = &p->Operations[i];
        kmt_va_req_t *vr = (kmt_va_req_t *)rq->data;
        {   /* each kind of change and each protection once (numbers only) */
            static struct { UINT type; UINT64 prot; } seen[24];
            static UINT nseen;
            UINT64 dp = op->OperationType == 3 ? op->Map.DrvProt : 0;
            UINT k = 0;
            while (k < nseen && (seen[k].type != (UINT)op->OperationType || seen[k].prot != dp)) k++;
            if (k == nseen && nseen < 24) {
                char line[200];
                seen[nseen].type = op->OperationType; seen[nseen++].prot = dp;
                _snprintf(line, sizeof(line), "[DXGHOST] UpdateGpuVA: kind of change %u, protection 0x%llx, words %llx %llx %llx %llx %llx\n", (UINT)op->OperationType, (unsigned long long)dp,
                          ((const UINT64 *)op)[1], ((const UINT64 *)op)[2], ((const UINT64 *)op)[3], ((const UINT64 *)op)[4], ((const UINT64 *)op)[5]);
                dxg_log(line);
            }
        }
        memset(rq_buf, 0, sizeof(rq_buf));
        rq->size = sizeof(kmt_va_req_t);
        if (op->OperationType == 0 || op->OperationType == 3) {
            rq->op = KMT_OP_MAP_GPUVA;
            rq->handle = p->hDevice;
            rq->handle2 = op->Map.hAllocation;
            vr->base = op->Map.BaseAddress;
            vr->off_pages = op->Map.AllocOff >> 12;
            vr->size = op->Map.SizeInBytes >> 12;
            if (op->OperationType == 3) {
                vr->prot = op->Map.Protection;
                vr->drv_prot = op->Map.DrvProt;
            }
            st = dxg_call_ex(rq_buf, sizeof(rq_buf), rp_buf, sizeof(rp_buf));
        } else if (op->OperationType == 1) {
            rq->op = KMT_OP_UNMAP_GPUVA;
            rq->handle = p->hDevice;
            rq->handle2 = (ULONG_PTR)NtCurrentTeb()->ClientId.UniqueProcess;
            vr->base = op->Unmap.BaseAddress;
            vr->size = op->Unmap.SizeInBytes;
            st = dxg_call_ex(rq_buf, sizeof(rq_buf), rp_buf, sizeof(rp_buf));
        }
    }
    if (!st && dxg_is_sync(p->hFenceObject)) {
        UINT s = p->hFenceObject - KMT_SYNC_BASE;
        dxg_tbl_lock();
        if (s < dxg_syncs_cap && dxg_syncs[s].used) {
            volatile UINT64 *vp = dxg_sync_val_ptr(s);
            UINT64 nv = p->FenceValue + 1;
            if (nv > *vp) *vp = nv;
        }
        dxg_tbl_unlock();
    }
    if (st) {
        char line[128];
        _snprintf(line, sizeof(line), "[DXGHOST] UpdateGpuVA(dev 0x%x n=%u): 0x%08x\n",
                  p->hDevice, p->NumOperations, (unsigned)st);
        dxg_log(line);
    }
    return st;
}

/* Contexts: CreateContextVirtual / DestroyContext / SetContextSchedulingPriority */
typedef struct {
    D3DKMT_HANDLE hDevice;
    UINT NodeOrdinal;
    UINT EngineAffinity;
    UINT Flags;
    void *pPrivateDriverData;
    UINT PrivateDriverDataSize;
    UINT ClientHint;
    D3DKMT_HANDLE hContext;
    UINT pad;
} DXG_CREATECONTEXTVIRTUAL;

NTSTATUS WINAPI NtGdiDdDDICreateContextVirtual( void *arg )
{
    DXG_CREATECONTEXTVIRTUAL *p = arg;
    kmt_req_t *rq;
    kmt_rep_t *rp;
    NTSTATUS st;
    if (!p || !dxg_is_dev(p->hDevice)) return STATUS_INVALID_PARAMETER;
    if (p->PrivateDriverDataSize > MYOS_KMT_DATA_MAX) return STATUS_INVALID_PARAMETER;
    rq = dxg_heap_alloc(sizeof(*rq)); rp = dxg_heap_alloc(sizeof(*rp));
    if (!rq || !rp) { if (rq) dxg_heap_free(rq); if (rp) dxg_heap_free(rp); return STATUS_NO_MEMORY; }
    memset(rq, 0, KMT_REQ_HEAD);
    rq->op = KMT_OP_CREATE_CONTEXT;
    rq->handle = p->hDevice;
    rq->type = p->NodeOrdinal;
    rq->flags = p->Flags;
    rq->handle2 = p->EngineAffinity;
    rq->size = p->PrivateDriverDataSize;
    if (p->pPrivateDriverData && rq->size) memcpy(rq->data, p->pPrivateDriverData, rq->size);
    st = dxg_call(rq, rp);
    if (!st) {
        p->hContext = (D3DKMT_HANDLE)rp->u.raw[0];
        dxg_ctx_set_node(p->hContext, p->NodeOrdinal, p->hDevice);
        if (p->pPrivateDriverData && rp->size)
            memcpy(p->pPrivateDriverData, rp->data, rp->size < p->PrivateDriverDataSize ? rp->size : p->PrivateDriverDataSize);
    }
    {
        static int logged;
        if (st || logged++ < 20) {
            char line[128];
            _snprintf(line, sizeof(line), "[DXGHOST] CreateContextVirtual(dev 0x%x, node %u): 0x%08x -> ctx 0x%x\n",
                      p->hDevice, p->NodeOrdinal, (unsigned)st, !st ? p->hContext : 0);
            dxg_log(line);
        }
    }
    dxg_heap_free(rq); dxg_heap_free(rp);
    return st;
}

NTSTATUS WINAPI NtGdiDdDDIDestroyContext( void *arg )
{
    UINT *hctx = arg;
    if (!hctx || !dxg_is_ctx(*hctx)) return STATUS_INVALID_PARAMETER;
    return dxg_simple(KMT_OP_DESTROY_CONTEXT, 0, *hctx, NULL);
}

NTSTATUS WINAPI NtGdiDdDDISetContextSchedulingPriority( void *arg )
{
    return arg ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

NTSTATUS WINAPI NtGdiDdDDIWaitForIdle( void *arg )
{
    if (!arg) return STATUS_INVALID_PARAMETER;
    if (dxg_fence_sec) {
        UINT snap[DXG_MAX_NODES];
        for (UINT n = 0; n < DXG_MAX_NODES; n++) snap[n] = dxg_last_node_fence[n];
        for (UINT n = 0; n < DXG_MAX_NODES; n++) {
            if (snap[n] && !dxg_node_fence_done(n, snap[n]))
                dxg_wait_kmt_fence(n, snap[n]);
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtGdiDdDDIGetDeviceState( void *arg )
{
    /* D3DKMT_GETDEVICESTATE: hDevice, StateType, ExecutionState (1 = ACTIVE) */
    struct { D3DKMT_HANDLE hDevice; UINT StateType; UINT ExecutionState; } *p = arg;
    if (!p || !dxg_is_dev(p->hDevice)) return STATUS_INVALID_PARAMETER;
    if (p->StateType == 1) p->ExecutionState = dxg_dev_lost(p->hDevice) ? 3 : 1;            /* D3DKMT_DEVICEEXECUTION_HUNG, _ACTIVE */
    return STATUS_SUCCESS;
}

/* Command submission and GPU sync objects (stage M4) */
typedef struct {
    UINT64 Commands;
    UINT CommandLength;
    UINT Flags;
    UINT64 PresentHistoryToken;
    UINT BroadcastContextCount;
    D3DKMT_HANDLE BroadcastContext[64];
    UINT pad0;
    void *pPrivateDriverData;
    UINT PrivateDriverDataSize;
    UINT NumPrimaries;
    D3DKMT_HANDLE WrittenPrimaries[16];
    UINT NumHistoryBuffers;
    UINT pad1;
    D3DKMT_HANDLE *HistoryBufferArray;
} DXG_SUBMITCOMMAND;

typedef struct {
    UINT ObjectCount;
    UINT pad0;
    const D3DKMT_HANDLE *ObjectHandleArray;
    UINT Flags;
    UINT BroadcastContextCount;
    const D3DKMT_HANDLE *BroadcastContextArray;
    union {
        UINT64 FenceValue;
        HANDLE CpuEventHandle;
        const UINT64 *MonitoredFenceValueArray;
        UINT64 Reserved[8];
    };
} DXG_SIGNALSYNCGPU2;

typedef struct {
    D3DKMT_HANDLE hContext;
    UINT ObjectCount;
    const D3DKMT_HANDLE *ObjectHandleArray;
    union {
        const UINT64 *MonitoredFenceValueArray;
        UINT64 Reserved[8];
    };
} DXG_SIGNALSYNCGPU;

NTSTATUS WINAPI NtGdiDdDDISubmitCommand( void *arg )
{
    DXG_SUBMITCOMMAND *p = arg;
    unsigned char sbuf[KMT_REQ_HEAD + sizeof(kmt_submit_req_t) + 512];
    unsigned char rp_buf[KMT_REP_HEAD];
    kmt_req_t *rq;
    kmt_rep_t *rp = (kmt_rep_t *)rp_buf;
    kmt_submit_req_t *sr;
    NTSTATUS st = STATUS_SUCCESS;
    UINT cnt, req_sz;
    int use_heap = 0;
    if (!p || !p->BroadcastContextCount || p->BroadcastContextCount > 64) return STATUS_INVALID_PARAMETER;
    if (sizeof(kmt_submit_req_t) + p->PrivateDriverDataSize > MYOS_KMT_DATA_MAX) return STATUS_INVALID_PARAMETER;
    req_sz = KMT_REQ_HEAD + sizeof(kmt_submit_req_t) + p->PrivateDriverDataSize;
    if (req_sz <= sizeof(sbuf)) {
        rq = (kmt_req_t *)sbuf;
    } else {
        rq = dxg_heap_alloc(req_sz);
        if (!rq) return STATUS_NO_MEMORY;
        use_heap = 1;
    }
    cnt = p->BroadcastContextCount;
    for (UINT i = 0; i < cnt && !st; i++) {
        D3DKMT_HANDLE hctx = p->BroadcastContext[i];
        if (!dxg_is_ctx(hctx)) { st = STATUS_INVALID_HANDLE; break; }
        dxg_ctx_wait_drain(hctx);
        memset(rq, 0, KMT_REQ_HEAD + sizeof(kmt_submit_req_t));
        rq->op = KMT_OP_SUBMIT_COMMAND;
        rq->handle = hctx;
        rq->flags = dxg_fence_sec ? KMT_SUBMIT_ASYNC_BIT : 0;
        sr = (kmt_submit_req_t *)rq->data;
        sr->commands_va = p->Commands;
        sr->command_len = p->CommandLength;
        sr->flags = p->Flags;
        sr->umd_priv_size = p->PrivateDriverDataSize;
        if (p->pPrivateDriverData && p->PrivateDriverDataSize)
            memcpy(rq->data + sizeof(*sr), p->pPrivateDriverData, p->PrivateDriverDataSize);
        rq->size = sizeof(*sr) + p->PrivateDriverDataSize;
        st = dxg_call_ex(rq, req_sz, rp_buf, sizeof(rp_buf));
        if (st == DXG_DEVICE_LOST) dxg_ctx_lost(hctx);
        if (!st) {
            UINT nd = (UINT)rp->u.raw[0];
            UINT kf = (UINT)rp->u.raw[1];
            if (nd < DXG_MAX_NODES) {
                dxg_last_node_fence[nd] = kf;
                dxg_last_submit_node = nd;
            }
        }
    }
    {
        static int logged;
        if (logged++ < 15 || st) {
            char line[160];
            _snprintf(line, sizeof(line), "[DXGHOST] SubmitCommand(ctx 0x%x, va 0x%llx, len 0x%x, priv %u, flags 0x%x): 0x%08x\n",
                      p->BroadcastContext[0], (unsigned long long)p->Commands, p->CommandLength,
                      p->PrivateDriverDataSize, p->Flags, (unsigned)st);
            dxg_log(line);
        }
    }
    if (use_heap) dxg_heap_free(rq);
    return st;
}

NTSTATUS WINAPI NtGdiDdDDISignalSynchronizationObjectFromGpu2( void *arg )
{
    DXG_SIGNALSYNCGPU2 *p = arg;
    UINT nd = dxg_last_submit_node;
    if (!p) return STATUS_INVALID_PARAMETER;
    if (p->BroadcastContextCount && p->BroadcastContextArray && dxg_is_ctx(p->BroadcastContextArray[0]))
        nd = dxg_ctx_get_node(p->BroadcastContextArray[0], nd);
    if (nd >= DXG_MAX_NODES) nd = 0;
    if (p->Flags & 2u) {                                     /* D3DDDICB_SIGNALFLAGS.EnqueueCpuEvent (bit 1) */
        UINT kf = dxg_last_node_fence[nd];
        if (!dxg_node_fence_done(nd, kf)) dxg_wait_kmt_fence(nd, kf);
        if (p->CpuEventHandle) NtSetEvent(p->CpuEventHandle, NULL);
        return STATUS_SUCCESS;
    }
    if (p->ObjectHandleArray) {
        UINT kf = dxg_last_node_fence[nd];
        int waited = 0;
        for (UINT i = 0; i < p->ObjectCount; i++) {
            UINT h = p->ObjectHandleArray[i];
            if (dxg_is_sync(h)) {
                UINT s = h - KMT_SYNC_BASE;
                int ok = 0;
                UINT stype = 0;
                HANDLE cpu_ev = NULL;
                dxg_tbl_lock();
                if (s < dxg_syncs_cap && dxg_syncs[s].used) {
                    ok = 1;
                    stype = dxg_syncs[s].type;
                    cpu_ev = dxg_syncs[s].cpu_event;
                }
                dxg_tbl_unlock();
                if (!ok) continue;
                if (stype == D3DDDI_CPU_NOTIFICATION) {
                    if (cpu_ev) {
                        if (!waited && kf && !dxg_node_fence_done(nd, kf)) {
                            dxg_wait_kmt_fence(nd, kf);
                            waited = 1;
                        }
                        NtSetEvent(cpu_ev, NULL);
                    }
                } else if (p->MonitoredFenceValueArray) {
                    dxg_signal_kmt_fence(s, nd, kf, p->MonitoredFenceValueArray[i]);
                }
            }
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtGdiDdDDISignalSynchronizationObjectFromGpu( void *arg )
{
    DXG_SIGNALSYNCGPU *p = arg;
    UINT nd = dxg_last_submit_node;
    if (!p) return STATUS_INVALID_PARAMETER;
    nd = dxg_ctx_get_node(p->hContext, nd);
    if (nd >= DXG_MAX_NODES) nd = 0;
    if (p->ObjectHandleArray) {
        UINT kf = dxg_last_node_fence[nd];
        int waited = 0;
        for (UINT i = 0; i < p->ObjectCount; i++) {
            UINT h = p->ObjectHandleArray[i];
            if (dxg_is_sync(h)) {
                UINT s = h - KMT_SYNC_BASE;
                int ok = 0;
                UINT stype = 0;
                HANDLE cpu_ev = NULL;
                dxg_tbl_lock();
                if (s < dxg_syncs_cap && dxg_syncs[s].used) {
                    ok = 1;
                    stype = dxg_syncs[s].type;
                    cpu_ev = dxg_syncs[s].cpu_event;
                }
                dxg_tbl_unlock();
                if (!ok) continue;
                if (stype == D3DDDI_CPU_NOTIFICATION) {
                    if (cpu_ev) {
                        if (!waited && kf && !dxg_node_fence_done(nd, kf)) {
                            dxg_wait_kmt_fence(nd, kf);
                            waited = 1;
                        }
                        NtSetEvent(cpu_ev, NULL);
                    }
                } else if (p->MonitoredFenceValueArray) {
                    dxg_signal_kmt_fence(s, nd, kf, p->MonitoredFenceValueArray[i]);
                }
            }
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtGdiDdDDIWaitForSynchronizationObjectFromGpu( void *arg )
{
    struct {
        D3DKMT_HANDLE hContext;
        UINT ObjectCount;
        const D3DKMT_HANDLE *ObjectHandleArray;
        const UINT64 *MonitoredFenceValueArray;
    } *p = arg;
    if (!p) return STATUS_INVALID_PARAMETER;
    /* Two contexts on one node are two channels that run independently (Nvidia), so a wait counts on the same node
       too.  It was skipped there and done only for the last known signal: Chrome's GPU process started its graphics
       work before its upload had finished (the GPU read address 0 - a page fault - in one start of three). */
    if (dxg_fence_sec && p->ObjectHandleArray && p->MonitoredFenceValueArray) {
        for (UINT i = 0; i < p->ObjectCount; i++) {
            UINT h = p->ObjectHandleArray[i];
            if (!dxg_is_sync(h)) continue;
            UINT s = h - KMT_SYNC_BASE;
            volatile UINT64 *vp = NULL;
            dxg_tbl_lock();
            if (s < dxg_syncs_cap && dxg_syncs[s].used) vp = dxg_sync_val_ptr(s);
            dxg_tbl_unlock();
            if (!vp || *vp >= p->MonitoredFenceValueArray[i]) continue;
            dxg_ctx_wait_add(p->hContext, s, p->MonitoredFenceValueArray[i]);
        }
    }
    return STATUS_SUCCESS;
}

/* Presentation & display timing (stage M5) */
typedef struct {
    D3DKMT_HANDLE hContext;
    UINT pad0;
    HWND hWindow;
    UINT VidPnSourceId;
    D3DKMT_HANDLE hSource;
    D3DKMT_HANDLE hDestination;
    UINT Color;
    RECT DstRect;
    RECT SrcRect;
    UINT SubRectCnt;
    UINT pad1;
    const RECT *pSrcSubRects;
    UINT PresentCount;
    UINT FlipInterval;
    UINT Flags;
    UINT BroadcastContextCount;
    D3DKMT_HANDLE BroadcastContext[64];
} DXG_PRESENT_HEAD;

static inline size_t dxg_tile_y_off(UINT pitch, UINT xb, UINT y)
{
    return ((size_t)(y / 32) * (pitch / 128) + xb / 128) * 4096 + (xb % 128) / 16 * 512 + (y % 32) * 16 + xb % 16;
}

#define DXG_MAX_STG_VIEWS 12
static struct { UINT sec_id, lru; HANDLE sec; void *va; int pins; } dxg_stg_views[DXG_MAX_STG_VIEWS];
static UINT dxg_stg_view_lru;

/* a surface's picture, mapped here; the view stays until dxg_unpin_view (another present may need the room) */
static void *dxg_open_sec_view(UINT sec_id)
{
    static const WCHAR hex[] = {'0','1','2','3','4','5','6','7','8','9','a','b','c','d','e','f'};
    static const WCHAR pfx[] = {'\\','B','a','s','e','N','a','m','e','d','O','b','j','e','c','t','s','\\','M','y','o','s','D','x','g','A','_',0};
    WCHAR wname[64];
    int pos = 0, slot = -1;
    UNICODE_STRING us;
    OBJECT_ATTRIBUTES oa;
    HANDLE sec = NULL;
    void *view = NULL;
    SIZE_T vsize = 0;
    dxg_tbl_lock();
    for (int i = 0; i < DXG_MAX_STG_VIEWS; i++) {
        if (dxg_stg_views[i].sec_id == sec_id && dxg_stg_views[i].va) {
            void *ret = dxg_stg_views[i].va;
            dxg_stg_views[i].lru = ++dxg_stg_view_lru;
            dxg_stg_views[i].pins++;
            dxg_tbl_unlock();
            return ret;
        }
    }
    dxg_tbl_unlock();
    for (int i = 0; pfx[i]; i++) wname[pos++] = pfx[i];
    for (int sh = 28; sh >= 0; sh -= 4) wname[pos++] = hex[(sec_id >> sh) & 0xf];
    wname[pos] = 0;
    us.Buffer = wname; us.Length = (USHORT)(pos * sizeof(WCHAR)); us.MaximumLength = us.Length + sizeof(WCHAR);
    InitializeObjectAttributes(&oa, &us, OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NtOpenSection(&sec, SECTION_MAP_READ | SECTION_MAP_WRITE, &oa)) return NULL;
    if (NtMapViewOfSection(sec, (HANDLE)(LONG_PTR)-1, &view, 0, 0, NULL, &vsize, ViewShare, 0, PAGE_READWRITE) || !view) {
        NtClose(sec);
        return NULL;
    }
    dxg_tbl_lock();
    for (int i = 0; i < DXG_MAX_STG_VIEWS; i++) {
        if (dxg_stg_views[i].sec_id == sec_id && dxg_stg_views[i].va) {
            void *already = dxg_stg_views[i].va;
            dxg_stg_views[i].lru = ++dxg_stg_view_lru;
            dxg_stg_views[i].pins++;
            dxg_tbl_unlock();
            NtUnmapViewOfSection((HANDLE)(LONG_PTR)-1, view);
            NtClose(sec);
            return already;
        }
    }
    for (int i = 0; i < DXG_MAX_STG_VIEWS; i++)
        if (!dxg_stg_views[i].va) { slot = i; break; }
    if (slot < 0) {
        UINT best = ~0u;
        for (int i = 0; i < DXG_MAX_STG_VIEWS; i++)
            if (!dxg_stg_views[i].pins && dxg_stg_views[i].lru < best) { best = dxg_stg_views[i].lru; slot = i; }
        if (slot < 0) {                                       /* all in use: no picture this time */
            dxg_tbl_unlock();
            NtUnmapViewOfSection((HANDLE)(LONG_PTR)-1, view);
            NtClose(sec);
            return NULL;
        }
        if (dxg_stg_views[slot].va) NtUnmapViewOfSection((HANDLE)(LONG_PTR)-1, dxg_stg_views[slot].va);
        if (dxg_stg_views[slot].sec) NtClose(dxg_stg_views[slot].sec);
        memset(&dxg_stg_views[slot], 0, sizeof(dxg_stg_views[slot]));
    }
    dxg_stg_views[slot].sec_id = sec_id; dxg_stg_views[slot].sec = sec; dxg_stg_views[slot].va = view;
    dxg_stg_views[slot].lru = ++dxg_stg_view_lru; dxg_stg_views[slot].pins = 1;
    dxg_tbl_unlock();
    return view;
}

static void dxg_unpin_view(UINT sec_id)
{
    dxg_tbl_lock();
    for (int i = 0; i < DXG_MAX_STG_VIEWS; i++)
        if (dxg_stg_views[i].sec_id == sec_id && dxg_stg_views[i].pins > 0) { dxg_stg_views[i].pins--; break; }
    dxg_tbl_unlock();
}

/* ---- Presents that do not hold the program up (2026-12-23) -----------------------------------------------------
   The GPU copies a presented picture into a surface both sides can read (and stretches it for a program that draws
   at 96 DPI).  The program's thread used to wait for that copy - and so for everything the GPU still had to draw for
   the picture -, then carried it to the window itself: processor and graphics took turns.  Now the program hands
   the copy over and goes on with its next picture; a thread of our own waits for the copy's fence and takes the
   picture to the window.  At most KMT_PRESENT_RING pictures are on their way, then the program waits (Windows' frame
   latency).  Only where the host says that the copy stands in order with the program's own drawing (u.raw[3] of
   KMT_OP_PRESENT_BLT); MYOS_PRESENT_SYNC=1 keeps the old way. */
typedef struct {
    struct myos_present_place place;
    const void *bits;                                          /* NULL: for the window manager, not for a canvas of ours */
    UINT pitch, node, fence, token, sec_id;
} dxg_pres_t;
#define DXG_PRES_QUEUE 4
static dxg_pres_t dxg_pres_q[DXG_PRES_QUEUE];
static volatile LONG dxg_pres_head, dxg_pres_tail;             /* the next to show, the next free place */
static volatile LONG dxg_pres_state;                           /* 0 not started, 1 being started, 2 runs, 3 not possible */
static volatile LONG dxg_pres_lock_word;                       /* one present of this process at a time */
static HANDLE dxg_pres_work, dxg_pres_room;                    /* auto-reset events */
static volatile LONG dxg_pres_copy_us;                         /* time the thread spent copying, for the statistics */
static volatile LONG dxg_pres_done_token[8];                   /* surfaces to give back with the next request */
static void dxg_pres_give_back(UINT token)
{
    for (int i = 0; token && i < 8; i++)
        if (!InterlockedCompareExchange(&dxg_pres_done_token[i], (LONG)token, 0)) break;
}

static void dxg_pres_thread(void *arg)
{
    (void)arg;
    for (;;) {
        dxg_pres_t *p;
        while (dxg_pres_head == dxg_pres_tail) NtWaitForSingleObject(dxg_pres_work, FALSE, NULL);
        p = &dxg_pres_q[(ULONG)dxg_pres_head % DXG_PRES_QUEUE];
        dxg_wait_kmt_fence(p->node, p->fence);
        {
            LARGE_INTEGER t0, t1, f;
            NtQueryPerformanceCounter(&t0, &f);
            if (p->bits) myos_dxg_present_copy(&p->place, p->bits, p->pitch);
            else if (myos_layer_send(p->place.hwnd, p->sec_id, p->pitch, p->token)) p->token = 0;    /* it comes back later */
            NtQueryPerformanceCounter(&t1, NULL);
            if (f.QuadPart > 0) InterlockedExchangeAdd(&dxg_pres_copy_us, (LONG)((t1.QuadPart - t0.QuadPart) * 1000000 / f.QuadPart));
        }
        if (p->bits) dxg_unpin_view(p->sec_id);
        dxg_pres_give_back(p->token);
        InterlockedIncrement(&dxg_pres_head);
        NtSetEvent(dxg_pres_room, NULL);
    }
}

/* may presents of this process go the asynchronous way?  Starts the thread at the first question. */
static int dxg_pres_ready(void)
{
    if (dxg_pres_state == 2) return 1;
    if (dxg_pres_state == 3) return 0;
    if (InterlockedCompareExchange(&dxg_pres_state, 1, 0)) return dxg_pres_state == 2;
    {
        const char *ev = myos_getenv("MYOS_PRESENT_SYNC");
        int ok = !(ev && ev[0] == '1');
        if (ok && !dxg_pres_work) ok = !NtCreateEvent(&dxg_pres_work, EVENT_ALL_ACCESS, NULL, SynchronizationEvent, FALSE);
        if (ok && !dxg_pres_room) ok = !NtCreateEvent(&dxg_pres_room, EVENT_ALL_ACCESS, NULL, SynchronizationEvent, FALSE);
        if (ok) ok = myos_thread_create(dxg_pres_thread, NULL, 128 * 1024) >= 0;
        InterlockedExchange(&dxg_pres_state, ok ? 2 : 3);
        return ok;
    }
}

static void dxg_pres_lock(void)
{
    int ms = 0;
    while (InterlockedCompareExchange(&dxg_pres_lock_word, 1, 0)) {
        LARGE_INTEGER d;
        for (int sp = 0; sp < 512 && dxg_pres_lock_word; sp++) dxg_cpu_pause();
        if (!dxg_pres_lock_word) continue;
        if (++ms > 5000) break;                                /* its thread was ended inside a present */
        d.QuadPart = -10000;
        NtDelayExecution(FALSE, &d);
    }
}

/* until at most `left` pictures are on their way to a window */
static void dxg_pres_wait(LONG left)
{
    while (dxg_pres_state == 2 && dxg_pres_tail - dxg_pres_head > left) {
        LARGE_INTEGER d;
        d.QuadPart = -500000;                                  /* 50 ms, then look again */
        NtWaitForSingleObject(dxg_pres_room, FALSE, &d);
    }
}

NTSTATUS WINAPI NtGdiDdDDIPresent( void *arg )
{
    DXG_PRESENT_HEAD *p = arg;
    RECT rc;
    int w = 0, h = 0;
    const void *bits = NULL;
    UINT pitch = 0;
    NTSTATUS bst = STATUS_NOT_SUPPORTED;
    if (!p) return STATUS_INVALID_PARAMETER;
    {
        static int ptrace = -1, dlog = 0;
        if (ptrace < 0) {
            const char *ev = myos_getenv("MYOS_PRESENT_TRACE");
            ptrace = (ev && ev[0] == '1') ? 1 : 0;
        }
        if (ptrace && dlog++ < 20) {
            char line[240];
            _snprintf(line, sizeof(line), "[DXGHOST-DBG] Present enter: hwnd=%p ctx=0x%x src=0x%x is_alloc=%d srcRc=(%d,%d,%d,%d) dstRc=(%d,%d,%d,%d) sub=%u fl=0x%x\n",
                      p->hWindow, p->hContext, p->hSource, dxg_is_alloc(p->hSource),
                      (int)p->SrcRect.left, (int)p->SrcRect.top, (int)p->SrcRect.right, (int)p->SrcRect.bottom,
                      (int)p->DstRect.left, (int)p->DstRect.top, (int)p->DstRect.right, (int)p->DstRect.bottom,
                      p->SubRectCnt, p->Flags);
            dxg_log(line);
        }
    }
    if (!dxg_is_alloc(p->hSource)) return STATUS_SUCCESS;
    dxg_tbl_lock();
    int s = dxg_alloc_find(p->hSource);
    dxg_tbl_unlock();
    if (s < 0) return STATUS_INVALID_HANDLE;
    rc = p->SrcRect;
    if (rc.right <= rc.left || rc.bottom <= rc.top) {
        if (p->SubRectCnt && p->pSrcSubRects) {
            rc = p->pSrcSubRects[0];
            for (UINT i = 1; i < p->SubRectCnt && i < 64; i++) {
                if (p->pSrcSubRects[i].left < rc.left) rc.left = p->pSrcSubRects[i].left;
                if (p->pSrcSubRects[i].top < rc.top) rc.top = p->pSrcSubRects[i].top;
                if (p->pSrcSubRects[i].right > rc.right) rc.right = p->pSrcSubRects[i].right;
                if (p->pSrcSubRects[i].bottom > rc.bottom) rc.bottom = p->pSrcSubRects[i].bottom;
            }
        }
    }
    if (rc.right <= rc.left || rc.bottom <= rc.top) rc = p->DstRect;
    w = rc.right - rc.left;
    h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192) return STATUS_SUCCESS;

    LARGE_INTEGER pf_t0, pf_t1, pf_t2, pf_freq;
    pf_t0.QuadPart = pf_t1.QuadPart = pf_t2.QuadPart = pf_freq.QuadPart = 0;
    NtQueryPerformanceCounter(&pf_t0, &pf_freq);

    /* where the picture goes and how large it is on the screen; not a window with a canvas of its own: the
       ordinary drawing path */
    struct myos_present_place place;
    int pw = w, ph = h, async, went_async = 0, layered = 0;
    BOOL direct = p->hWindow && myos_dxg_present_place(p->hWindow, w, h, &pw, &ph, &place);
    BOOL layer = !direct && p->hWindow && dxg_is_ctx(p->hContext) && myos_layer_place(p->hWindow, w, h);
    UINT sec_id = 0;
    /* A window of our own: pictures that follow each other quickly go to the window manager without the copy into the canvas.  The place stays known: the way back when it
       does not take one. */
    if (direct && dxg_is_ctx(p->hContext)) {
        int lw = 0, lh = 0;
        layer = myos_layer_own_place(p->hWindow, w, h, &lw, &lh) && lw == pw && lh == ph;
    }
    if (!direct) { pw = w; ph = h; }
    async = (direct || layer) && dxg_is_ctx(p->hContext) && dxg_fence_sec && dxg_pres_ready();

    dxg_pres_lock();
    dxg_pres_wait(async ? KMT_PRESENT_RING - 1 : 0);           /* room for this one; else behind the ones on their way */
    if (layer) myos_layer_wait(p->hWindow, 1);                 /* the one that is shown, no second one that waits to be */
    /* ask myosdxg.sys to resolve CCS + detile hSource -> linear STAGINGSURFACE on the GPU, stretched if need be */
    if (dxg_is_ctx(p->hContext)) {
        unsigned char rq_buf[KMT_REQ_HEAD + sizeof(kmt_present_req_t)];
        unsigned char rp_buf[KMT_REP_HEAD];
        kmt_req_t *rq = (kmt_req_t *)rq_buf;
        kmt_rep_t *rp = (kmt_rep_t *)rp_buf;
        kmt_present_req_t pq;
        memset(rq_buf, 0, sizeof(rq_buf));
        memset(&pq, 0, sizeof(pq));
        rq->op = KMT_OP_PRESENT_BLT;
        rq->handle = p->hContext;
        rq->handle2 = p->hSource;
        rq->type = (UINT)w;
        rq->flags = (UINT)h;
        rq->size = sizeof(pq);
        pq.dst_w = (UINT)pw; pq.dst_h = (UINT)ph; pq.async = (async ? KMT_PRESENT_ASYNC : 0) | (layer ? KMT_PRESENT_HOLD : 0);
        {
            int n = myos_layer_returned(pq.released, 8);
            for (int i = 0; i < 8 && n < 8; i++) if ((pq.released[n] = (UINT)InterlockedExchange(&dxg_pres_done_token[i], 0))) n++;
        }
        memcpy(rq->data, &pq, sizeof(pq));
        bst = dxg_call_ex(rq_buf, sizeof(rq_buf), rp_buf, sizeof(rp_buf));
        if (bst && (pw != w || ph != h)) {                     /* a driver that does not stretch: the window's drawing path does */
            direct = FALSE; layer = FALSE; pw = w; ph = h; async = 0;
            memset(&pq, 0, sizeof(pq));
            memcpy(rq->data, &pq, sizeof(pq));
            bst = dxg_call_ex(rq_buf, sizeof(rq_buf), rp_buf, sizeof(rp_buf));
        }
        if (!bst && rp->u.raw[0]) {
            UINT token = (UINT)rp->u.raw[4];
            sec_id = (UINT)rp->u.raw[0];
            pitch = (UINT)rp->u.raw[1];
            if (layer && token && !rp->u.raw[3]) layered = myos_layer_send(p->hWindow, sec_id, pitch, token);       /* the copy is done */
            if (!layered && !(layer && token && rp->u.raw[3])) bits = dxg_open_sec_view(sec_id);
            if (rp->u.raw[3] && (bits || (layer && token))) {  /* on its way: the thread shows it when it is there */
                dxg_pres_t *q = &dxg_pres_q[(ULONG)dxg_pres_tail % DXG_PRES_QUEUE];
                if (layer) memset(&q->place, 0, sizeof(q->place)); else q->place = place;
                q->place.hwnd = p->hWindow;
                q->bits = bits; q->pitch = pitch; q->sec_id = sec_id;
                q->node = (UINT)(rp->u.raw[3] >> 32); q->fence = (UINT)rp->u.raw[3]; q->token = token;
                InterlockedIncrement(&dxg_pres_tail);
                NtSetEvent(dxg_pres_work, NULL);
                went_async = 1;
            } else if (rp->u.raw[3]) {
                dxg_wait_kmt_fence((UINT)(rp->u.raw[3] >> 32), (UINT)rp->u.raw[3]);
                dxg_pres_give_back(token);
            } else if (!layered) dxg_pres_give_back(token);
        }
    }
    InterlockedExchange(&dxg_pres_lock_word, 0);
    if (!bits && !layered && !went_async) {
        void *va = NULL;
        static int flog;
        NTSTATUS lst = dxg_alloc_lock_cpu_va(p->hSource, 0, &va);
        if (flog++ < 8) {
            char line[200];
            _snprintf(line, sizeof(line), "[DXGHOST] Present(hwnd %p, ctx 0x%x, src 0x%x, %dx%d): no copy by the GPU (0x%08x), picture mapped: 0x%08x\n",
                      p->hWindow, p->hContext, p->hSource, w, h, (unsigned)bst, (unsigned)lst);
            dxg_log(line);
        }
        if (lst) return STATUS_UNSUCCESSFUL;
        bits = va;
        pitch = (UINT)w * 4;
        if (pw != w || ph != h) direct = FALSE;
    }
    NtQueryPerformanceCounter(&pf_t1, NULL);
    {
        static int logged;
        if (logged++ < 12) {
            const UINT *px = (const UINT *)bits;
            UINT stride_dw = pitch >= 4 ? pitch / 4 : (UINT)w;
            UINT corner = went_async || layered || h < 5 ? 0 : px[4 * stride_dw + 4];
            UINT mid = went_async || layered ? 0 : px[(h / 2) * stride_dw + (w / 2)];
            char line[220];
            _snprintf(line, sizeof(line), "[DXGHOST] Present(hwnd %p, src 0x%x, %dx%d -> %dx%d%s, blt=0x%08x pitch=%u, c4=%08x mid=%08x)\n",
                      p->hWindow, p->hSource, w, h, pw, ph, went_async ? layer ? ", async, window manager" : ", async" : layered ? ", window manager" : direct ? "" : ", drawn", (unsigned)bst, pitch, corner, mid);
            dxg_log(line);
        }
    }
    if (p->hWindow && bits && !went_async) {
        if (!direct || !myos_dxg_present_copy(&place, bits, pitch)) {
            HDC dc = NtUserGetDC(p->hWindow);
            if (dc) {
                UINT stride_dw = pitch >= (UINT)w * 4 ? pitch / 4 : (UINT)w;
                BITMAPINFO bmi;
                memset(&bmi, 0, sizeof(bmi));
                bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
                bmi.bmiHeader.biWidth = (LONG)stride_dw;
                bmi.bmiHeader.biHeight = -h;
                bmi.bmiHeader.biPlanes = 1;
                bmi.bmiHeader.biBitCount = 32;
                bmi.bmiHeader.biCompression = BI_RGB;
                bmi.bmiHeader.biSizeImage = (DWORD)((size_t)stride_dw * h * 4);
                NtGdiStretchDIBitsInternal(dc, 0, 0, w, h, 0, 0, w, h,
                                           bits, &bmi, DIB_RGB_COLORS, SRCCOPY,
                                           sizeof(bmi), bmi.bmiHeader.biSizeImage, NULL);
                NtUserReleaseDC(p->hWindow, dc);
            }
        }
    }
    if (sec_id && bits && !went_async) dxg_unpin_view(sec_id);
    if (pf_freq.QuadPart > 0) {
        static ULONGLONG st_start, st_blt_us, st_dib_us;
        static UINT st_cnt;
        NtQueryPerformanceCounter(&pf_t2, NULL);
        if (!st_start) st_start = (ULONGLONG)pf_t0.QuadPart;
        st_blt_us += (ULONGLONG)(pf_t1.QuadPart - pf_t0.QuadPart) * 1000000ULL / (ULONGLONG)pf_freq.QuadPart;
        st_dib_us += (ULONGLONG)(pf_t2.QuadPart - pf_t1.QuadPart) * 1000000ULL / (ULONGLONG)pf_freq.QuadPart;
        if (++st_cnt >= 200) {
            ULONGLONG dt_ms = ((ULONGLONG)pf_t2.QuadPart - st_start) * 1000ULL / (ULONGLONG)pf_freq.QuadPart;
            UINT fps = dt_ms ? (UINT)(st_cnt * 1000ULL / dt_ms) : 0;
            char line[200];
            /* blt = the program's time in the present (waiting for room included), dib = carrying the picture to the
               window (async: in our own thread) */
            if (went_async) st_dib_us = (ULONGLONG)(ULONG)InterlockedExchange(&dxg_pres_copy_us, 0);
            _snprintf(line, sizeof(line), "[DXGHOST] Present stats: %u frames (%dx%d -> %dx%d%s) in %llu ms (%u fps), avg blt=%llu us dib=%llu us\n",
                      st_cnt, w, h, pw, ph, went_async ? layer ? ", async, window manager" : ", async" : layered ? ", window manager" : "", (unsigned long long)dt_ms, fps,
                      (unsigned long long)(st_blt_us / st_cnt), (unsigned long long)(st_dib_us / st_cnt));
            dxg_log(line);
            st_start = (ULONGLONG)pf_t2.QuadPart;
            st_blt_us = st_dib_us = 0;
            st_cnt = 0;
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtGdiDdDDIWaitForVerticalBlankEvent( void *arg )
{
    return arg ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

NTSTATUS WINAPI NtGdiDdDDIGetScanLine( void *arg )
{
    struct { D3DKMT_HANDLE hAdapter; UINT VidPnSourceId; BOOLEAN InVerticalBlank; UINT ScanLine; } *p = arg;
    if (!p) return STATUS_INVALID_PARAMETER;
    p->InVerticalBlank = TRUE;
    p->ScanLine = 0;
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtGdiDdDDIGetDisplayModeList( void *arg )
{
    typedef struct {
        UINT Width, Height, Format, IntegerRefreshRate;
        UINT RefreshNum, RefreshDen;
        UINT ScanLineOrdering, DisplayOrientation, DisplayFixedOutput, Flags;
    } DXG_DMODE;
    struct { D3DKMT_HANDLE hAdapter; UINT VidPnSourceId; DXG_DMODE *pModeList; UINT ModeCount; } *p = arg;
    kmt_req_t *rq;
    kmt_rep_t *rp;
    NTSTATUS st;
    UINT cnt = 0;
    if (!p) return STATUS_INVALID_PARAMETER;
    rq = dxg_heap_alloc(sizeof(*rq)); rp = dxg_heap_alloc(sizeof(*rp));
    if (rq && rp) {
        memset(rq, 0, KMT_REQ_HEAD);
        rq->op = KMT_OP_GET_MODES;
        st = dxg_call(rq, rp);
        if (!st) cnt = (UINT)rp->u.raw[0];
    }
    if (cnt == 0) {
        if (rq) dxg_heap_free(rq);
        if (rp) dxg_heap_free(rp);
        if (!p->pModeList) { p->ModeCount = 1; return STATUS_SUCCESS; }
        if (p->ModeCount >= 1) {
            int sw = get_system_metrics(0), sh = get_system_metrics(1);
            if (sw <= 0) sw = 1536;
            if (sh <= 0) sh = 1024;
            memset(p->pModeList, 0, sizeof(DXG_DMODE));
            p->pModeList[0].Width = (UINT)sw; p->pModeList[0].Height = (UINT)sh;
            p->pModeList[0].Format = 22; p->pModeList[0].IntegerRefreshRate = 60;
            p->pModeList[0].RefreshNum = 60; p->pModeList[0].RefreshDen = 1;
            p->pModeList[0].ScanLineOrdering = 1;
            p->ModeCount = 1;
        }
        return STATUS_SUCCESS;
    }
    if (!p->pModeList) {
        p->ModeCount = cnt;
        if (rq) dxg_heap_free(rq);
        if (rp) dxg_heap_free(rp);
        return STATUS_SUCCESS;
    }
    {
        const kmt_mode_t *km = (const kmt_mode_t *)rp->data;
        UINT n = p->ModeCount < cnt ? p->ModeCount : cnt;
        for (UINT i = 0; i < n; i++) {
            UINT den = km[i].refresh_den ? km[i].refresh_den : 1;
            memset(&p->pModeList[i], 0, sizeof(DXG_DMODE));
            p->pModeList[i].Width = km[i].width;
            p->pModeList[i].Height = km[i].height;
            p->pModeList[i].Format = 22;                      /* D3DDDIFMT_X8R8G8B8 */
            p->pModeList[i].IntegerRefreshRate = (km[i].refresh_num + den / 2) / den;
            p->pModeList[i].RefreshNum = km[i].refresh_num;
            p->pModeList[i].RefreshDen = den;
            p->pModeList[i].ScanLineOrdering = 1;             /* PROGRESSIVE */
        }
        p->ModeCount = n;
    }
    if (rq) dxg_heap_free(rq);
    if (rp) dxg_heap_free(rp);
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtGdiDdDDILock( void *arg )
{
    struct {
        D3DKMT_HANDLE hDevice, hAllocation;
        UINT PrivateDriverData, NumPages;
        const UINT *pPages;
        void *pData;
        UINT Flags;
    } *p = arg;
    void *va = NULL;
    NTSTATUS st;
    if (!p) return STATUS_INVALID_PARAMETER;
    if (!dxg_is_alloc(p->hAllocation)) return STATUS_INVALID_HANDLE;
    st = dxg_alloc_lock_cpu_va(p->hAllocation, 1, &va);
    if (!st) p->pData = va;
    else {
        char line[128];
        _snprintf(line, sizeof(line), "[DXGHOST] Lock(alloc 0x%x): 0x%08x\n", p->hAllocation, (unsigned)st);
        dxg_log(line);
    }
    return st;
}

NTSTATUS WINAPI NtGdiDdDDIUnlock( void *arg )
{
    struct { D3DKMT_HANDLE hDevice; UINT NumAllocations; const D3DKMT_HANDLE *phAllocations; } *p = arg;
    if (!p) return STATUS_INVALID_PARAMETER;
    if (p->phAllocations) {
        for (UINT i = 0; i < p->NumAllocations; i++)
            if (dxg_is_alloc(p->phAllocations[i])) dxg_alloc_unlock_cpu_va(p->phAllocations[i]);
    }
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtGdiDdDDICreateContext( void *arg )
{
    struct {
        D3DKMT_HANDLE hDevice;
        UINT NodeOrdinal, EngineAffinity, Flags;
        void *pPrivateDriverData;
        UINT PrivateDriverDataSize, ClientHint;
        D3DKMT_HANDLE hContext;
        void *pCommandBuffer;
        UINT CommandBufferSize;
        void *pAllocationList;
        UINT AllocationListSize;
        void *pPatchLocationList;
        UINT PatchLocationListSize;
        void *CommandBuffer;
    } *p = arg;
    kmt_req_t *rq;
    kmt_rep_t *rp;
    NTSTATUS st;
    if (!p || !dxg_is_dev(p->hDevice)) return STATUS_INVALID_PARAMETER;
    if (p->PrivateDriverDataSize > MYOS_KMT_DATA_MAX) return STATUS_INVALID_PARAMETER;
    rq = dxg_heap_alloc(sizeof(*rq)); rp = dxg_heap_alloc(sizeof(*rp));
    if (!rq || !rp) { if (rq) dxg_heap_free(rq); if (rp) dxg_heap_free(rp); return STATUS_NO_MEMORY; }
    memset(rq, 0, KMT_REQ_HEAD);
    rq->op = KMT_OP_CREATE_CONTEXT;
    rq->handle = p->hDevice;
    rq->type = p->NodeOrdinal;
    rq->flags = p->Flags;
    rq->handle2 = p->EngineAffinity ? p->EngineAffinity : 1;
    rq->size = p->PrivateDriverDataSize;
    if (p->pPrivateDriverData && rq->size) memcpy(rq->data, p->pPrivateDriverData, rq->size);
    st = dxg_call(rq, rp);
    if (!st) {
        p->hContext = (D3DKMT_HANDLE)rp->u.raw[0];
        dxg_ctx_set_node(p->hContext, p->NodeOrdinal, p->hDevice);
        if (p->pPrivateDriverData && rp->size) memcpy(p->pPrivateDriverData, rp->data, rp->size < p->PrivateDriverDataSize ? rp->size : p->PrivateDriverDataSize);
    }
    {
        static int logged;
        if (st || logged++ < 20) {
            char line[128];
            _snprintf(line, sizeof(line), "[DXGHOST] CreateContext(dev 0x%x, node %u): 0x%08x -> ctx 0x%x\n",
                      p->hDevice, p->NodeOrdinal, (unsigned)st, !st ? p->hContext : 0);
            dxg_log(line);
        }
    }
    dxg_heap_free(rq); dxg_heap_free(rp);
    return st;
}

NTSTATUS WINAPI NtGdiDdDDISetDisplayMode( void *arg )
{
    if (!arg) return STATUS_INVALID_PARAMETER;
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtGdiDdDDIQueryAllocationResidency( void *arg )
{
    struct {
        D3DKMT_HANDLE hDevice, hResource;
        const D3DKMT_HANDLE *phAllocationList;
        UINT AllocationCount;
        UINT *pResidencyStatus;
    } *p = arg;
    if (!p) return STATUS_INVALID_PARAMETER;
    if (p->pResidencyStatus) {
        UINT n = p->AllocationCount ? p->AllocationCount : 1;
        for (UINT i = 0; i < n; i++) p->pResidencyStatus[i] = 1; /* D3DDDI_ALLOCATIONRESIDENCYSTATUS_RESIDENTINGPUMEMORY */
    }
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtGdiDdDDIGetSharedPrimaryHandle( void *arg )
{
    if (!arg) return STATUS_INVALID_PARAMETER;
    dxg_log("[DXGHOST] GetSharedPrimaryHandle -> NOT_SUPPORTED\n");
    return STATUS_NOT_SUPPORTED;
}

NTSTATUS WINAPI NtGdiDdDDISignalSynchronizationObject( void *arg )
{
    struct {
        D3DKMT_HANDLE hContext;
        UINT ObjectCount;
        D3DKMT_HANDLE ObjectHandleArray[32];
        UINT Flags;
    } *p = arg;
    UINT nd, kf;
    int waited = 0;
    if (!p) return STATUS_INVALID_PARAMETER;
    nd = dxg_ctx_get_node(p->hContext, dxg_last_submit_node);
    if (nd >= DXG_MAX_NODES) nd = 0;
    kf = dxg_last_node_fence[nd];
    for (UINT i = 0; i < p->ObjectCount && i < 32; i++) {
        UINT h = p->ObjectHandleArray[i];
        if (!dxg_is_sync(h)) continue;
        UINT s = h - KMT_SYNC_BASE;
        UINT stype = 0;
        HANDLE cpu_ev = NULL;
        dxg_tbl_lock();
        if (s < dxg_syncs_cap && dxg_syncs[s].used) {
            stype = dxg_syncs[s].type;
            cpu_ev = dxg_syncs[s].cpu_event;
        }
        dxg_tbl_unlock();
        if (stype == D3DDDI_CPU_NOTIFICATION && cpu_ev) {
            if (!waited && kf && !dxg_node_fence_done(nd, kf)) {
                dxg_wait_kmt_fence(nd, kf);
                waited = 1;
            }
            NtSetEvent(cpu_ev, NULL);
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI NtGdiDdDDIWaitForSynchronizationObject( void *arg )
{
    struct {
        D3DKMT_HANDLE hContext;
        UINT ObjectCount;
        D3DKMT_HANDLE ObjectHandleArray[32];
    } *p = arg;
    if (!p) return STATUS_INVALID_PARAMETER;
    if (dxg_fence_sec) {
        for (UINT i = 0; i < p->ObjectCount && i < 32; i++) {
            UINT h = p->ObjectHandleArray[i];
            if (!dxg_is_sync(h)) continue;
            UINT s = h - KMT_SYNC_BASE;
            UINT last_nd = 0, last_kf = 0;
            dxg_tbl_lock();
            if (s < dxg_syncs_cap && dxg_syncs[s].used) {
                last_nd = dxg_syncs[s].last_node;
                last_kf = dxg_syncs[s].last_kmt_fence;
            }
            dxg_tbl_unlock();
            /* also on the same node: another context there is another channel (see the FromGpu wait) */
            if (last_kf && last_nd < DXG_MAX_NODES && !dxg_node_fence_done(last_nd, last_kf))
                dxg_wait_kmt_fence(last_nd, last_kf);
        }
    }
    return STATUS_SUCCESS;
}

/* ---- remaining D3DKMT system calls (log once when first hit) ---- */
static void dxg_unimpl(const char *name, int *seen)
{
    char line[96];
    if (*seen) return;
    *seen = 1;
    _snprintf(line, sizeof(line), "[DXGHOST] %s: not implemented yet\n", name);
    dxg_log(line);
}
#define DXG_UNIMPL(n) NTSTATUS WINAPI NtGdiDdDDI##n( void *desc ) { static int seen; (void)desc; dxg_unimpl("D3DKMT" #n, &seen); return STATUS_NOT_IMPLEMENTED; }
DXG_UNIMPL(CreateHwQueue)
DXG_UNIMPL(DestroyHwQueue)
DXG_UNIMPL(Render)
DXG_UNIMPL(SetGammaRamp)
DXG_UNIMPL(SubmitCommandToHwQueue)
DXG_UNIMPL(SubmitSignalSyncObjectsToHwQueue)
DXG_UNIMPL(SubmitWaitForSyncObjectsToHwQueue)
