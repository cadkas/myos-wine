/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
#ifndef CHILD_VM_H
#define CHILD_VM_H

/* Address-space operations through an authorized child creation handle. */
enum {
    CHILD_VM_RELEASE = 1,
    CHILD_VM_TOP_DOWN = 2,
    CHILD_VM_QUERY = 4,
    CHILD_VM_CHECK_COMMIT = 8, /* validate without applying */
    CHILD_VM_COMMIT_READ = 16,
    CHILD_VM_COMMIT_WRITE = 32,
    CHILD_VM_COMMIT_NOACCESS = 64,
    CHILD_VM_DECOMMIT = 128,
    /* Combine one data protection with one of these operation modifiers. */
    CHILD_VM_PROTECT = 256, /* fourth argument points to the old uint32_t protection */
    CHILD_VM_RESERVE_DATA = 512,
    CHILD_VM_RESERVE_COMMIT = 1024,
    CHILD_VM_GUARD = 2048,
    CHILD_VM_RESET = 4096,
    /* With CHILD_VM_COMMIT_READ / _WRITE: the pages are executable (PAGE_EXECUTE_READ /
     * PAGE_EXECUTE_READWRITE; PAGE_EXECUTE is mapped readable, as on x86 Windows).  The Chromium
     * sandbox in Firefox commits its interception thunks this way in the suspended child. */
    CHILD_VM_EXEC = 8192,
    CHILD_VM_STUB_WRITE_COPY = 16384, /* x64 ntdll stub pages, with CHILD_VM_PROTECT */
    CHILD_VM_DATA_MASK = CHILD_VM_COMMIT_READ | CHILD_VM_COMMIT_WRITE | CHILD_VM_COMMIT_NOACCESS
};

enum {
    CHILD_VM_INVALID_HANDLE = -1,
    CHILD_VM_ACCESS_DENIED = -2,
    CHILD_VM_INVALID_PARAMETER = -3,
    CHILD_VM_CONFLICT = -4,
    CHILD_VM_NO_MEMORY = -5,
    CHILD_VM_NOT_RESERVED = -6,
    CHILD_VM_BAD_BUFFER = -7,
    CHILD_VM_NOT_COMMITTED = -8
};

#include <stdint.h>

#define CHILD_VM_RESERVATION  0x20u
#define CHILD_VM_SECTION_VIEW 0x40u
#define CHILD_VM_REGION_MASK  (CHILD_VM_RESERVATION | CHILD_VM_SECTION_VIEW)

/* VM access bits on task handles, using the corresponding Windows rights. */
#define CHILD_VM_CREATOR      0x01u
#define CHILD_VM_ACCESS_OP    0x08u
#define CHILD_VM_ACCESS_READ  0x10u
#define CHILD_VM_ACCESS_WRITE 0x20u
/* PROCESS_DUP_HANDLE is tracked with the access restrictions on native task handles. */
#define PROCESS_ACCESS_DUP_HANDLE 0x40u
#define CHILD_VM_ACCESS_MASK  (CHILD_VM_ACCESS_OP | CHILD_VM_ACCESS_READ | CHILD_VM_ACCESS_WRITE)
#define TASK_HANDLE_ACCESS_MASK (CHILD_VM_ACCESS_MASK | PROCESS_ACCESS_DUP_HANDLE)

enum {
    CHILD_VM_VIEW_COPY = 8,
    CHILD_VM_VIEW_UNMAP = 1,
    CHILD_VM_VIEW_TOP_DOWN = 2
};

typedef struct {
    uint64_t base;
    uint64_t size;
    uint64_t offset;
    uint64_t limit;
    uint64_t base_ptr;
    uint64_t size_ptr;
    uint64_t offset_ptr;
    uint32_t mapping;
    uint32_t protect;
    uint32_t flags;
    uint32_t reserved;
} child_vm_view_args_t;

/* Protection values returned by the protect operation match Win32 PAGE_* values. */
enum {
    CHILD_VM_DATA_NOACCESS = 1,
    CHILD_VM_DATA_READ = 2,
    CHILD_VM_DATA_WRITE = 4,
    CHILD_VM_DATA_WRITE_COPY = 8,     /* PAGE_WRITECOPY */
    CHILD_VM_DATA_EXEC_READ = 0x20,     /* PAGE_EXECUTE_READ */
    CHILD_VM_DATA_EXEC_WRITE = 0x40,    /* PAGE_EXECUTE_READWRITE */
    CHILD_VM_DATA_EXEC_WRITE_COPY = 0x80,       /* PAGE_EXECUTE_WRITECOPY */
    CHILD_VM_DATA_GUARD = 0x100
};

#define CHILD_VM_PROT_WRITABLE(p) (((p) & (CHILD_VM_DATA_WRITE | CHILD_VM_DATA_EXEC_WRITE)) != 0)
#define CHILD_VM_PROT_EXEC(p)     (((p) & (CHILD_VM_DATA_EXEC_READ | CHILD_VM_DATA_EXEC_WRITE)) != 0)


#endif
