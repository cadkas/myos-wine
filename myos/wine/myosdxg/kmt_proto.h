/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
/* kmt_proto.h - the D3DKMT bridge between Windows programs (win32u's NtGdiDdDDI* calls) and MyOS' dxgkrnl in the
 * driver host (myosdxg.sys): one device control on \Device\DxgKrnl, a request in, a reply out (at most 7936 bytes each
 * way: the driver host's device layer).  Shared by wine/myosdxg/myosdxg.c and wine/win32u_myos/dxghost.c. */
#ifndef MYOS_KMT_PROTO_H
#define MYOS_KMT_PROTO_H

#define MYOS_KMT_IOCTL       0x00232700u      /* CTL_CODE(FILE_DEVICE_VIDEO, 0x9C0, METHOD_BUFFERED, FILE_ANY_ACCESS) */
#define MYOS_KMT_DATA_MAX    7680u

enum {
    KMT_OP_ADAPTER = 1,                       /* -> u.adapter: is there a full WDDM adapter, its LUID, nodes, ids */
    KMT_OP_QUERY_ADAPTER_INFO = 2,            /* type, data in -> data out (KMTQAITYPE_*) */
    KMT_OP_ESCAPE = 3,                        /* handle = device (0 = adapter), handle2 = context, type = flags; data in -> out */
    KMT_OP_CREATE_DEVICE = 4,                 /* handle = the calling process's id, type = D3DKMT_CREATEDEVICEFLAGS -> u.raw[0] = device */
    KMT_OP_DESTROY_DEVICE = 5,                /* handle = device */
    KMT_OP_CREATE_ALLOCATION = 6,             /* handle = device, flags = create flags; data = kmt_alloc_req_t -> kmt_alloc_rep_t */
    KMT_OP_DESTROY_ALLOCATION = 7,            /* handle = device, handle2 = hResource, type = count; data = UINT[count] */
    KMT_OP_RESERVE_GPUVA = 8,                 /* handle = device (or 0), handle2 = pid; data = kmt_va_req_t -> u.raw[0] = va */
    KMT_OP_FREE_GPUVA = 9,                    /* handle = device (or 0), handle2 = pid; data = kmt_va_req_t */
    KMT_OP_MAP_GPUVA = 10,                    /* handle = device, handle2 = hAlloc; data = kmt_va_req_t -> u.raw[0] = va */
    KMT_OP_UNMAP_GPUVA = 11,                  /* handle = device, handle2 = pid; data = kmt_va_req_t */
    KMT_OP_CREATE_CONTEXT = 12,               /* handle = device, type = node, flags = flags, handle2 = affinity; data = priv -> u.raw[0] = ctx */
    KMT_OP_DESTROY_CONTEXT = 13,              /* handle = ctx */
    KMT_OP_SUBMIT_COMMAND = 14,               /* handle = ctx; data = kmt_submit_req_t + umd private data */
    KMT_OP_PRESENT_BLT = 15,                  /* handle = ctx, handle2 = hSource; type = w, flags = h (bit 31 = direct primary); data = kmt_present_req_t (or none)
                                               * -> u.raw[0]=sec_id, [1]=pitch, [2]=size, [3]=node << 32 | fence (0 = the picture is there), [4]=surface token */
    KMT_OP_CREATE_FENCE_PAGE = 16,            /* handle = dev -> u.raw[0]=sec_id, [1]=gpu_va (4 KB shared CPU+GPU monitored fence page) */
    KMT_OP_GET_MODES = 17,                    /* -> u.raw[0]=count, data = kmt_mode_t[count] */
    KMT_OP_SET_MODE = 18,                     /* type = w, flags = h -> live mode change */
    KMT_OP_BRIGHTNESS = 19,                   /* type = 0 get / 1 set, flags = pct -> u.raw[0] = pct */
    KMT_OP_SIGNAL_FENCE = 20,                 /* handle = dev, handle2 = kmt_fence, type = node, flags = sync_idx; data = uint64 val */
    KMT_OP_WAIT_FENCE = 21,                   /* type = node, handle = kmt_fence (0 = wait all active nodes) */
    /* Driver-private data larger than MYOS_KMT_DATA_MAX (Intel's Alder Lake drivers ask QueryAdapterInfo for
       9516 bytes): a staging buffer in the host, filled and read in pieces. */
    KMT_OP_BIG_BEGIN = 22,                    /* type = total bytes (<= MYOS_KMT_BIG_MAX) -> u.raw[0] = token */
    KMT_OP_BIG_PUT = 23,                      /* handle = token, handle2 = offset; data = a piece */
    KMT_OP_BIG_GET = 24,                      /* handle = token, handle2 = offset, type = bytes wanted -> data */
    KMT_OP_BIG_END = 25,                      /* handle = token */
    KMT_OP_QUERY_ADAPTER_INFO_BIG = 26,       /* type = KMTQAITYPE_UMDRIVERPRIVATE, handle = token: in and out = the staging buffer */
    KMT_OP_ESCAPE_BIG = 27,                   /* like KMT_OP_ESCAPE; data = unsigned long long token */
};

#define MYOS_KMT_BIG_MAX     (4u << 20)

#define KMT_PRESENT_DIRECT_BIT 0x80000000u
#define KMT_SUBMIT_ASYNC_BIT   0x80000000u    /* in kmt_req_t.flags: return immediately without waiting for GPU fence */
#define KMT_WAIT_POLL_BIT      0x80000000u    /* in kmt_req_t.flags for KMT_OP_WAIT_FENCE: poll QueryCurrentFence without blocking */
#define KMT_QAI_WOW64_BIT      0x80000000u    /* in kmt_req_t.flags: caller is a 32-bit WoW64 process (OpenGLDriverNameWow / VulkanDriverNameWow) */
#define KMT_SEC_OFF_SLAB_BIT   0x80000000u    /* in kmt_alloc_rep_t.sec_off[i]: sec_id is a shared process slab; low bits = byte offset */
#define KMT_SEC_OFF_WHOLE_BIT  0x40000000u    /* in kmt_alloc_rep_t.sec_off[i]: small-buffer 2 MB slab (map whole even on WoW64) */
#define KMT_SEC_OFF_MASK       0x3fffffffu
#define KMT_ESC_AUX_BIT        0x80000000u    /* in kmt_req_t.flags for KMT_OP_ESCAPE: kmt_esc_aux_t + esc + aux user buffer */

typedef struct {
    unsigned int esc_len;                     /* bytes of D3DKMTEscape PrivateDriverData */
    unsigned int ptr_off;                     /* byte offset in PrivateDriverData of 64-bit user pointer */
    unsigned int aux_len;                     /* bytes marshaled from/to that user pointer */
    unsigned int pad;
} kmt_esc_aux_t;

typedef struct {
    unsigned int width, height, refresh_num, refresh_den;
} kmt_mode_t;

/* KMT_OP_PRESENT_BLT: how the caller wants the picture.  async: the answer comes as soon as the copy is handed to the
   GPU; the caller waits for the fence in raw[3], takes the picture out of the surface and names the surface (raw[4]) in
   released[] of a later request - until then it is not used again.  At most KMT_PRESENT_RING pictures are on their way to a window of
   the program itself; the window manager keeps the one it shows (KMT_PRESENT_HOLD), so there are KMT_PRESENT_SURFACES per size. */
#define KMT_PRESENT_RING 2
#define KMT_PRESENT_SURFACES 3
#define KMT_PRESENT_ASYNC 1u                  /* async: do not wait for the copy where the driver allows it (raw[3] = its fence) */
#define KMT_PRESENT_HOLD  2u                  /* the surface stays the program's also when the copy is done (raw[3] = 0, raw[4] = its name) */
typedef struct {
    unsigned int dst_w, dst_h;                /* size of the picture wanted: the GPU stretches (0 = as the source) */
    unsigned int async;
    unsigned int released[8];
} kmt_present_req_t;

#define KMT_ALLOC_BATCH_MAX 8
/* kmt_req_t.type of KMT_OP_CREATE_ALLOCATION: one of the allocations lies over memory the program already has
   (D3DDDI_ALLOCATIONINFO.pSystemMem).  Intel's Gen12 drivers keep the translation table for compressed surfaces
   there; it belongs to the program's own contexts, so the host lets those do the copy of a present. */
#define KMT_ALLOC_OWN_MEMORY 0x534du

typedef struct {
    unsigned int num_allocs;
    unsigned int res_priv_size;
    unsigned int alloc_priv_size[KMT_ALLOC_BATCH_MAX];
    unsigned int alloc_flags[KMT_ALLOC_BATCH_MAX];
    unsigned int vidpn_src[KMT_ALLOC_BATCH_MAX];
    unsigned int create_flags;                /* D3DKMT_CREATEALLOCATIONFLAGS */
    /* followed by res_priv_size bytes, then alloc_priv_size[0] bytes, ... */
} kmt_alloc_req_t;

typedef struct {
    unsigned int hResource;
    unsigned int num_allocs;
    unsigned int hAlloc[KMT_ALLOC_BATCH_MAX];
    unsigned int sec_id[KMT_ALLOC_BATCH_MAX];
    unsigned int sec_off[KMT_ALLOC_BATCH_MAX];
    unsigned long long size[KMT_ALLOC_BATCH_MAX];
    unsigned int out_priv_size[KMT_ALLOC_BATCH_MAX];
    /* followed by updated alloc_priv_data[0..num_allocs-1] */
} kmt_alloc_rep_t;

typedef struct {
    unsigned long long base;
    unsigned long long min_va;
    unsigned long long max_va;
    unsigned long long size;                  /* bytes for reserve/free/unmap; pages for map */
    unsigned long long off_pages;             /* offset in 4-KB pages for map */
    unsigned long long prot;
    unsigned long long drv_prot;
    unsigned int res_type;
    unsigned int pad;
} kmt_va_req_t;

typedef struct {
    unsigned long long commands_va;
    unsigned int command_len;
    unsigned int flags;                       /* D3DKMT_SUBMITCOMMANDFLAGS */
    unsigned int umd_priv_size;
    unsigned int pad;
    /* followed by umd_priv_size bytes of UMD private driver data */
} kmt_submit_req_t;

typedef struct {
    unsigned int op, type, size, flags;       /* size = bytes of data that follow */
    unsigned long long handle, handle2;
    unsigned char data[MYOS_KMT_DATA_MAX];
} kmt_req_t;

typedef struct {
    int status;                               /* NTSTATUS */
    unsigned int size;                        /* bytes of data that follow */
    union {
        struct { unsigned int luid_low; int luid_high; unsigned int nodes, sources, vendor, device, subsys, revision, ddi_version, full; } adapter;
        unsigned long long raw[6];
    } u;
    unsigned char data[MYOS_KMT_DATA_MAX];
} kmt_rep_t;

#define KMT_REQ_HEAD  ((unsigned)(sizeof(kmt_req_t) - MYOS_KMT_DATA_MAX))
#define KMT_REP_HEAD  ((unsigned)(sizeof(kmt_rep_t) - MYOS_KMT_DATA_MAX))
#define MYOS_KMT_LUID_LOW  0x4d79u            /* the adapter's LUID (what DxgkDdiStartDevice was given) */

/* handle ranges owned by the driver host (top 8 bits = tag, low 24 bits = index; up to 16M handles/table) */
#define DXG_ADAPTER_HANDLE   0x4d790040u
#define KMT_HANDLE_MASK      0xff000000u
#define KMT_HANDLE_IDX_MASK  0x00ffffffu
#define KMT_DEV_BASE         0x41000000u      /* devices (host-side) */
#define KMT_PQ_BASE          0x42000000u      /* paging queues (client-side) */
#define KMT_SYNC_BASE        0x43000000u      /* sync objects (client-side) */
#define KMT_CTX_BASE         0x44000000u      /* contexts (host-side) */
#define KMT_RES_BASE         0x45000000u      /* resources (host-side) */
#define KMT_ALLOC_BASE       0x46000000u      /* allocations (host-side) */
#define KMT_STG_BASE         0x47000000u      /* present staging allocations (host-side) */
#define KMT_CTXALLOC_BASE    0x48000000u      /* context allocations (host-side) */
#define KMT_PROC_BASE        0x49000000u      /* KMD process handles (host-side) */

/* Monitored-fence shared buffer layout: 512 slots * 64 bytes (cache-line & 16-byte aligned for GPU
 * 4-word timestamp semaphores such as Nvidia PASCAL_COMPUTE_A SET_REPORT_SEMAPHORE) + 1 page for
 * per-node completed fence counters at qword offset KMT_FENCE_NODE_BASE_QW + node. */
#define KMT_FENCE_SLOTS         512u
#define KMT_FENCE_STRIDE_QW     8u            /* 64 bytes per monitored fence slot */
#define KMT_FENCE_NODE_BASE_QW  (KMT_FENCE_SLOTS * KMT_FENCE_STRIDE_QW)
#define KMT_FENCE_TOTAL_PAGES   9u            /* 32 KB fence slots + 4 KB node_done_fence[32] */

#endif
