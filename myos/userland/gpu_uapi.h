/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
/* gpu_uapi.h - the GPU syscall myos_gpu_ctl(op, arg) (kernel: drivers/intelgpu.c).
 *
 * One render engine (Intel Gen11), per-process GPU address space (48-bit PPGTT) that the program
 * manages itself ("softpin": it binds buffer objects at addresses it chooses), contexts that share
 * that address space, batch buffers executed in submission order, sync objects that are signalled
 * when a submission has finished.  Shared by the kernel and userland: plain C types only.
 *
 * Return values: >= 0 success (a handle, 0, or a count), negative = error (GPU_E*). */
#ifndef GPU_UAPI_H
#define GPU_UAPI_H

#include <stdint.h>

enum {
    GPU_OP_INFO        = 0,   /* arg: gpu_info_t * (out) */
    GPU_OP_BO_CREATE   = 1,   /* arg: gpu_bo_create_t * (size in, handle out); zero-filled memory */
    GPU_OP_BO_CLOSE    = 2,   /* arg: handle; waits until the GPU no longer uses it, unmaps, unbinds, frees */
    GPU_OP_BO_MAP      = 3,   /* arg: gpu_bo_map_t * (handle in, addr out): CPU mapping (write-back, coherent) */
    GPU_OP_BO_UNMAP    = 4,   /* arg: handle */
    GPU_OP_BO_BIND     = 5,   /* arg: gpu_bo_bind_t *: bind at gpu_va in the process address space (0 = unbind) */
    GPU_OP_BO_WAIT     = 6,   /* arg: gpu_bo_wait_t *: wait until idle; timeout_ms 0 = only ask (busy out) */
    GPU_OP_CTX_CREATE  = 7,   /* arg: unused; returns the context handle */
    GPU_OP_CTX_DESTROY = 8,   /* arg: context handle */
    GPU_OP_EXEC        = 9,   /* arg: gpu_exec_t * */
    GPU_OP_SYNC_CREATE = 10,  /* arg: GPU_SYNC_SIGNALED or 0; returns the sync object handle */
    GPU_OP_SYNC_DESTROY= 11,  /* arg: handle */
    GPU_OP_SYNC_WAIT   = 12,  /* arg: gpu_sync_wait_t * */
    GPU_OP_SYNC_RESET  = 13,  /* arg: handle: back to "no fence" */
    GPU_OP_SYNC_SIGNAL = 14,  /* arg: handle: signalled now (from the CPU) */
    GPU_OP_CTX_STATUS  = 15,  /* arg: gpu_ctx_status_t * */
    GPU_OP_TIMESTAMP   = 16,  /* arg: uint64_t * (out): the render engine's timestamp register */
    GPU_OP_SYNC_ATTACH = 17,  /* arg: gpu_sync_attach_t *: the sync object takes the fence of submission `seqno` */
    GPU_OP_STATS       = 18,  /* arg: gpu_stats_t * (out): driver counters */
    GPU_OP_TUNE        = 19,  /* arg: gpu_tune_t *: driver setting (administrators); old value out */
    GPU_OP_COUNT
};

enum {
    GPU_EINVAL  = -1,         /* bad handle / argument */
    GPU_ETIME   = -2,         /* timed out */
    GPU_ENOMEM  = -3,
    GPU_ENODEV  = -4,         /* no supported GPU or the driver is off (C:\MYOS\GPU.CFG driver=1) */
    GPU_EIO     = -5,         /* the context hung and was reset: create a new one */
    GPU_EACCES  = -6,
    GPU_EBUSY   = -7,
    GPU_ENOENT  = -8          /* sync object without a fence (and no GPU_SYNC_WAIT_SUBMIT) */
};

typedef struct {
    uint32_t version;         /* 1 */
    uint32_t device_id, revision, gen;
    uint32_t slice_mask, subslice_mask, eu_mask;   /* eu_mask: EUs enabled in every subslice */
    uint32_t eu_total;
    uint32_t cs_timestamp_hz; /* GPU_OP_TIMESTAMP ticks per second */
    uint32_t ppgtt_bits;      /* 48 */
    uint32_t max_bo_mb;       /* memory one process may hold in buffer objects */
    uint32_t subsys;          /* PCI subsystem vendor << 16 | device */
    uint32_t reserved[8];
} gpu_info_t;

typedef struct { uint64_t size; uint32_t handle, flags; } gpu_bo_create_t;
typedef struct { uint32_t handle, pad; uint64_t addr; } gpu_bo_map_t;
typedef struct { uint32_t handle, pad; uint64_t gpu_va; } gpu_bo_bind_t;
typedef struct { uint32_t handle, timeout_ms; uint32_t busy, pad; } gpu_bo_wait_t;

typedef struct {
    uint32_t ctx;             /* context handle */
    uint32_t flags;
    uint64_t batch_va;        /* GPU address of the batch (in the process address space); it ends with MI_BATCH_BUFFER_END */
    uint32_t batch_len;       /* bytes (informational) */
    uint32_t nbo;             /* buffer objects the batch uses: marked busy until it has finished */
    uint64_t bo_handles;      /* user pointer to uint32_t[nbo] */
    uint32_t out_sync;        /* sync object that gets this submission's fence (0 = none) */
    uint32_t pad;
    uint64_t seqno;           /* out: the submission's sequence number */
} gpu_exec_t;

#define GPU_SYNC_SIGNALED     1      /* GPU_OP_SYNC_CREATE flag */
#define GPU_SYNC_WAIT_ALL     1      /* gpu_sync_wait_t.flags: all instead of any */
#define GPU_SYNC_WAIT_SUBMIT  2      /*   a sync object without a fence is waited for, not an error */

typedef struct {
    uint64_t handles;         /* user pointer to uint32_t[count] */
    uint32_t count, flags;
    uint32_t timeout_ms;      /* 0 = only ask */
    uint32_t first;           /* out: index of a signalled one (any mode) */
} gpu_sync_wait_t;

typedef struct { uint32_t ctx, banned, hangs, pad; } gpu_ctx_status_t;
typedef struct { uint32_t handle, seqno; } gpu_sync_attach_t;

typedef struct {
    uint64_t requests, resets;
    uint32_t interrupts;      /* MSI handler runs */
    uint32_t irq_on;          /* 1 = completions by interrupt, 0 = polled */
    uint32_t kicks;           /* interrupts that finished a request (an idle CPU was woken for its waiter) */
    uint32_t ident_lost;      /* interrupt identities that never became valid */
    uint32_t spin_us, nap_ms; /* waiter tuning (GPU_TUNE_*) */
    uint32_t queued;          /* requests waiting behind the running one */
    uint32_t rc6_residency;   /* GT RC6 residency counter (1.28 us units), rises while the GT sleeps */
    uint32_t fw_held;         /* the driver holds forcewake (GT awake) right now */
    uint32_t fw_wakes;        /* forcewake acquisitions after an idle release */
    uint32_t rc6_on;          /* RC6 + power gating enabled (GPU.CFG rc6=1 or GPU_TUNE_RC6) */
    uint16_t freq_cur_mhz;    /* GT frequency now (RPSTAT1), and the part's range (RP_STATE_CAP) */
    uint16_t freq_max_mhz;
    uint16_t freq_min_mhz;
    uint16_t freq_req_mhz;    /* last GPU_TUNE_FREQ request (0 = none) */
    uint16_t gov_busy_pct;    /* busy share the clock governor measured in its last 100 ms window */
    uint16_t req_avg_10us;    /* mean time from submission to retire of a request in that window (10 us units) */
} gpu_stats_t;

enum {                         /* gpu_tune_t.key */
    GPU_TUNE_IRQ     = 1,     /* 0 = poll completions, 1 = interrupts (when MSI is available) */
    GPU_TUNE_SPIN_US = 2,     /* how long a waiter spins before it sleeps (0 = default) */
    GPU_TUNE_NAP_MS  = 3,     /* longest sleep of a waiter before it looks itself (0 = default) */
    GPU_TUNE_RC6     = 4,     /* 0 = RC6 + power gating off, 1 = on */
    GPU_TUNE_FREQ    = 5,     /* request this GT frequency in MHz (RPNSWREQ); 0 = leave it */
    GPU_TUNE_GOVLOG  = 6,     /* 1 = the clock governor logs a [GPU-GOV] line every second */
    GPU_TUNE_MOCS    = 7,     /* 0 = MOCS registers back to their power-on values, 1 = i915's table (new contexts) */
    GPU_TUNE_RPCS    = 8      /* 0 = new contexts do not ask for full slice/subslice/EU enablement, 1 = they do */
};
typedef struct { uint32_t key, value, old, pad; } gpu_tune_t;

#endif
