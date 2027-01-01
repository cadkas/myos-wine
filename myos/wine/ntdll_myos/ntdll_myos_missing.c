/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_missing.c — Missing ntdll exports needed by Wine DLLs
 *
 * Adds implementations for functions in Wine's ntdll.spec
 * that are not yet provided by Wine PE sources or ntdll_myos backend.
 *
 * Categories:
 *   - PE image functions (RtlImageRvaToSection, RtlFindExportedRoutineByName, etc.)
 *   - SEH handler (__C_specific_handler)
 *   - Loader functions (LdrEnumerateLoadedModules, LdrProcessRelocationBlock, etc.)
 *   - Thread/Process (NtCreateThread, NtCreateProcessEx, NtQueueApcThreadEx)
 *   - Math/CRT (sin, cos, _snprintf, etc.)
 *   - i386 compat (Zw aliases need these, never called on x86_64)
 *   - Wine internals (data exports)
 */

#include <stdint.h>
#include <stddef.h>
#include "dll_debug.h"
#include "ntdll_myos_handles.h"   /* NT handle ranges (A4) */
extern void myos_print(const char *s);

/* MyOS syscall API */
extern int      myos_thread_create(void (*entry)(void*), void *arg, uint32_t stack_size);
extern int      myos_start_task(const char *filename, const char *cmdline);
extern int      myos_kill(uint32_t pid, int signum);
extern uint64_t myos_get_module_handle(const char *name);
extern int      myos_get_module_filename(uint64_t handle, char *buf, int buf_size);
extern int      myos_dlopen(const char *filename);
extern void    *myos_dlsym(int dll_handle, const char *symbol);

typedef long NTSTATUS;
typedef unsigned long ULONG;
typedef unsigned long DWORD;
typedef unsigned long ACCESS_MASK;
typedef unsigned short USHORT;
typedef unsigned short WCHAR;
typedef void *PVOID;
typedef void *HANDLE;
typedef long LONG;
typedef int BOOL;
typedef unsigned char BOOLEAN;
typedef unsigned char UCHAR;
typedef unsigned long long ULONG_PTR;
typedef int64_t LONGLONG;
typedef intptr_t INT_PTR;

#define STATUS_SUCCESS              ((NTSTATUS)0)
#define STATUS_NOT_IMPLEMENTED      ((NTSTATUS)0xC0000002L)
#define STATUS_NOT_SUPPORTED        ((NTSTATUS)0xC00000BBL)
#define STATUS_NO_MORE_ENTRIES      ((NTSTATUS)0x8000001AL)
#define STATUS_OBJECT_NAME_NOT_FOUND ((NTSTATUS)0xC0000034L)
#define STATUS_INVALID_PARAMETER    ((NTSTATUS)0xC000000DL)
#define STATUS_BUFFER_TOO_SMALL     ((NTSTATUS)0xC0000023L)
#define STATUS_BUFFER_OVERFLOW      ((NTSTATUS)0x80000005L)
#define STATUS_INVALID_HANDLE       ((NTSTATUS)0xC0000008L)
#define STATUS_INVALID_CID          ((NTSTATUS)0xC000000BL)
#define STATUS_INVALID_PARAMETER_2  ((NTSTATUS)0xC00000F0L)
#define STATUS_NO_MEMORY            ((NTSTATUS)0xC0000017L)
#define STATUS_DLL_NOT_FOUND        ((NTSTATUS)0xC0000135L)
#define STATUS_ENTRYPOINT_NOT_FOUND ((NTSTATUS)0xC0000139L)
#define STATUS_ORDINAL_NOT_FOUND    ((NTSTATUS)0xC0000138L)
#define STATUS_VARIABLE_NOT_FOUND   ((NTSTATUS)0xC0000100L)
#define STATUS_UNSUCCESSFUL         ((NTSTATUS)0xC0000001L)
#define STATUS_RXACT_INVALID_STATE  ((NTSTATUS)0xC000011CL)
#define STATUS_FILE_SYSTEM_LIMITATION ((NTSTATUS)0xC0000427L)
#define STATUS_RANGE_NOT_FOUND      ((NTSTATUS)0xC000028CL)
#define STATUS_OBJECT_TYPE_MISMATCH ((NTSTATUS)0xC0000024L)
#define FALSE 0
#define TRUE 1

/* EXCEPTION_DISPOSITION */
#define ExceptionContinueExecution 0
#define ExceptionContinueSearch    1

/* Exception flags */
#define EXCEPTION_UNWINDING        0x02
#define EXCEPTION_EXIT_UNWIND      0x04
#define EXCEPTION_TARGET_UNWIND    0x20
#define EXCEPTION_EXECUTE_HANDLER  1
#define EXCEPTION_CONTINUE_SEARCH  0
/* #define EXCEPTION_CONTINUE_EXECUTION -1 -- filter return */

/* IMAGE relocation types */
#define IMAGE_REL_BASED_ABSOLUTE   0
#define IMAGE_REL_BASED_HIGH       1
#define IMAGE_REL_BASED_LOW        2
#define IMAGE_REL_BASED_HIGHLOW    3
#define IMAGE_REL_BASED_DIR64      10

extern void *memset(void *, int, unsigned long long);
extern void *memcpy(void *, const void *, unsigned long long);
extern void *memmove(void *, const void *, unsigned long long);
extern int   strcmp(const char *a, const char *b);
extern size_t strlen(const char *s);
extern char *strcpy(char *dst, const char *src);
extern void *myos_alloc(uint32_t size);
extern void myos_free(void *ptr);
extern void __attribute__((stdcall)) RtlCaptureContext(void *ContextRecord);
extern void * __attribute__((stdcall)) RtlAllocateHeap(HANDLE, ULONG, ULONG_PTR);
extern BOOLEAN __attribute__((stdcall)) RtlFreeHeap(HANDLE, ULONG, void *);
typedef struct _PEB_MIN {
    unsigned char _pad[0x30];
    HANDLE ProcessHeap;
} PEB_MIN;
extern PEB_MIN * __attribute__((stdcall)) RtlGetCurrentPeb(void);

#define STUB_NT(name) \
    NTSTATUS __attribute__((stdcall)) name(void) { return STATUS_NOT_IMPLEMENTED; }
#define STUB_SUCCESS(name) \
    NTSTATUS __attribute__((stdcall)) name(void) { return STATUS_SUCCESS; }

/* =====================================================================
 * PE image structure helpers (local, matching kernel/pe.h layout)
 * ===================================================================== */

typedef struct {
    uint16_t e_magic;
    uint8_t  _skip[58];
    uint32_t e_lfanew;
} __attribute__((packed)) dos_header_t;

typedef struct {
    uint16_t machine;
    uint16_t number_of_sections;
    uint32_t time_date_stamp;
    uint32_t pointer_to_symbol_table;
    uint32_t number_of_symbols;
    uint16_t size_of_optional_header;
    uint16_t characteristics;
} __attribute__((packed)) coff_header_t;

typedef struct {
    uint32_t virtual_address;
    uint32_t size;
} __attribute__((packed)) data_directory_t;

typedef struct {
    uint16_t magic;
    uint8_t  _skip1[14];
    uint32_t address_of_entry_point;
    uint32_t base_of_code;
    uint64_t image_base;
    uint32_t section_alignment;
    uint32_t file_alignment;
    uint8_t  _skip2[16];
    uint32_t size_of_image;
    uint32_t size_of_headers;
    uint8_t  _skip3[4];
    uint16_t subsystem;
    uint16_t dll_characteristics;
    uint64_t _skip4[4]; /* stack/heap reserve/commit */
    uint32_t loader_flags;
    uint32_t number_of_rva_and_sizes;
    data_directory_t data_directory[16];
} __attribute__((packed)) opt_header64_t;

typedef struct {
    char     name[8];
    uint32_t virtual_size;
    uint32_t virtual_address;
    uint32_t size_of_raw_data;
    uint32_t pointer_to_raw_data;
    uint32_t pointer_to_relocations;
    uint32_t pointer_to_linenumbers;
    uint16_t number_of_relocations;
    uint16_t number_of_linenumbers;
    uint32_t characteristics;
} __attribute__((packed)) section_header_t;

typedef struct {
    uint32_t characteristics;
    uint32_t time_date_stamp;
    uint16_t major_version;
    uint16_t minor_version;
    uint32_t name;
    uint32_t base;
    uint32_t number_of_functions;
    uint32_t number_of_names;
    uint32_t address_of_functions;
    uint32_t address_of_names;
    uint32_t address_of_name_ordinals;
} __attribute__((packed)) export_directory_t;

#define DATA_DIR_EXPORT    0

/* Helper: get pointer from RVA */
static inline void *rva_to_va(void *base, uint32_t rva) {
    return (char *)base + rva;
}

/* Helper: parse PE headers from image base */
static inline int pe_parse(void *base, coff_header_t **coff_out,
                           opt_header64_t **opt_out, section_header_t **sec_out)
{
    dos_header_t *dos = (dos_header_t *)base;
    if (!base || dos->e_magic != 0x5A4D) return -1;

    uint32_t *pe_sig = (uint32_t *)((char *)base + dos->e_lfanew);
    if (*pe_sig != 0x00004550) return -1;

    coff_header_t *coff = (coff_header_t *)(pe_sig + 1);
    opt_header64_t *opt = (opt_header64_t *)((char *)coff + sizeof(coff_header_t));
    section_header_t *sec = (section_header_t *)((char *)opt + coff->size_of_optional_header);

    if (coff_out) *coff_out = coff;
    if (opt_out) *opt_out = opt;
    if (sec_out) *sec_out = sec;
    return 0;
}

/* =====================================================================
 * PRIO 1: RtlImageRvaToSection — walk PE section headers
 * ===================================================================== */

void * __attribute__((stdcall)) RtlImageRvaToSection(
    void *NtHeaders, void *Base, ULONG Rva)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlImageRvaToSection");
    DBG_ARG_HEX("NtHeaders", NtHeaders);
    DBG_SEP(); DBG_ARG_HEX("Base", Base);
    DBG_SEP(); DBG_ARG_UINT("Rva", Rva);
    DBG_END_ARGS();
    (void)Base;
    if (!NtHeaders) return NULL;

    /* NtHeaders points to PE signature → COFF follows at +4 */
    coff_header_t *coff = (coff_header_t *)((char *)NtHeaders + 4);
    section_header_t *sec = (section_header_t *)((char *)coff + sizeof(coff_header_t) +
                                                  coff->size_of_optional_header);

    for (int i = 0; i < coff->number_of_sections; i++, sec++) {
        uint32_t sec_end = sec->virtual_address + sec->size_of_raw_data;
        if (Rva >= sec->virtual_address && Rva < sec_end)
            return sec;
    }
    return NULL;
}

/* =====================================================================
 * PRIO 1: RtlAddressInSectionTable — find VA of RVA (validated via sections)
 * ===================================================================== */

void * __attribute__((stdcall)) RtlAddressInSectionTable(
    void *NtHeaders, void *Base, ULONG Rva)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlAddressInSectionTable");
    DBG_ARG_HEX("NtHeaders", NtHeaders);
    DBG_SEP(); DBG_ARG_HEX("Base", Base);
    DBG_SEP(); DBG_ARG_UINT("Rva", Rva);
    DBG_END_ARGS();
    section_header_t *sec;

    if (!NtHeaders || !Base) return NULL;
    sec = RtlImageRvaToSection(NtHeaders, Base, Rva);
    if (!sec) return NULL;
    return (char *)Base + sec->pointer_to_raw_data + (Rva - sec->virtual_address);
}

/* =====================================================================
 * PRIO 1: RtlFindExportedRoutineByName — PE export table binary search
 * ===================================================================== */

void * __attribute__((stdcall)) RtlFindExportedRoutineByName(void *ImageBase, const char *Name)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlFindExportedRoutineByName"); DBG_ARG_HEX("ImageBase", ImageBase); DBG_SEP(); DBG_ARG_STR("Name", Name); DBG_END_ARGS();
    if (!ImageBase || !Name) return NULL;

    coff_header_t *coff;
    opt_header64_t *opt;
    if (pe_parse(ImageBase, &coff, &opt, NULL) != 0) return NULL;

    if (opt->number_of_rva_and_sizes <= DATA_DIR_EXPORT) return NULL;
    data_directory_t *exp_dd = &opt->data_directory[DATA_DIR_EXPORT];
    if (exp_dd->virtual_address == 0 || exp_dd->size == 0) return NULL;

    export_directory_t *exports = rva_to_va(ImageBase, exp_dd->virtual_address);

    uint32_t *name_ptrs = rva_to_va(ImageBase, exports->address_of_names);
    uint16_t *ordinals  = rva_to_va(ImageBase, exports->address_of_name_ordinals);
    uint32_t *functions = rva_to_va(ImageBase, exports->address_of_functions);

    /* Binary search through name table (names are sorted) */
    int lo = 0, hi = (int)exports->number_of_names - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        const char *exp_name = rva_to_va(ImageBase, name_ptrs[mid]);
        int cmp = strcmp(exp_name, Name);
        if (cmp == 0) {
            uint16_t ord = ordinals[mid];
            if (ord >= exports->number_of_functions || functions[ord] == 0) return NULL;
            void *proc = rva_to_va(ImageBase, functions[ord]);
            /* If address falls inside export directory, it's a forwarder — return NULL */
            if ((char *)proc >= (char *)exports &&
                (char *)proc < (char *)exports + exp_dd->size)
                return NULL;
            return proc;
        }
        if (cmp > 0) hi = mid - 1;
        else lo = mid + 1;
    }
    return NULL;
}

/* =====================================================================
 * PRIO 1: __C_specific_handler — MSVC SEH dispatcher
 *
 * Handles __try/__except and __try/__finally blocks.
 * Uses SCOPE_TABLE from .pdata/.xdata in the PE image.
 * ===================================================================== */

/* SCOPE_TABLE structures used by __C_specific_handler */
typedef struct {
    ULONG BeginAddress;
    ULONG EndAddress;
    ULONG HandlerAddress;
    ULONG JumpTarget;
} SCOPE_RECORD;

typedef struct {
    ULONG Count;
    SCOPE_RECORD ScopeRecord[1]; /* variable length */
} SCOPE_TABLE;

/* x86_64 EXCEPTION_RECORD */
typedef struct _EXCEPTION_RECORD {
    ULONG ExceptionCode;
    ULONG ExceptionFlags;
    struct _EXCEPTION_RECORD *ExceptionRecord;
    void *ExceptionAddress;
    ULONG NumberParameters;
    ULONG_PTR ExceptionInformation[15];
} EXCEPTION_RECORD;

/* Minimal CONTEXT — keep size/alignment compatible with AMD64 CONTEXT. */
typedef struct __attribute__((aligned(16))) { uint8_t _opaque[1232]; } CONTEXT;

typedef struct _APC_CALLBACK_DATA {
    ULONG_PTR Parameter;
    CONTEXT *ContextRecord;
    ULONG_PTR Reserved0;
    ULONG_PTR Reserved1;
} APC_CALLBACK_DATA;

/* EXCEPTION_POINTERS */
typedef struct {
    EXCEPTION_RECORD *ExceptionRecord;
    CONTEXT *ContextRecord;
} EXCEPTION_POINTERS;

/* DISPATCHER_CONTEXT for x86_64 */
typedef struct {
    ULONG_PTR ControlPc;
    ULONG_PTR ImageBase;
    void     *FunctionEntry;     /* RUNTIME_FUNCTION* */
    ULONG_PTR EstablisherFrame;
    ULONG_PTR TargetPc;          /* used during unwind */
    CONTEXT  *ContextRecord;
    void     *LanguageHandler;
    void     *HandlerData;       /* points to SCOPE_TABLE */
    void     *HistoryTable;
    ULONG     ScopeIndex;
    BOOLEAN   ControlPcIsUnwound;
    uint8_t  *NonVolatileRegisters;
} DISPATCHER_CONTEXT;

/* External: RtlUnwindEx and filter execution helper */
extern void __attribute__((stdcall)) RtlUnwindEx(
    void *TargetFrame, void *TargetIp, EXCEPTION_RECORD *ExceptionRecord,
    void *ReturnValue, CONTEXT *ContextRecord, void *HistoryTable);

/* Filter execution helper — calls the filter/finally function
 * On x86_64, the filter receives: RCX=ptrs/TRUE, RDX=frame, R8=handler, R9=NV regs
 * We use ms_abi calling convention */
typedef LONG (__attribute__((ms_abi)) *filter_func_t)(void *arg, void *frame,
                                                       void *handler, void *nv_regs);

/* Does the unwinding end inside this scope (or in its __except block)?  Compilers cut a scope into pieces, a __try .. __finally around a __try .. __except has one for
 * the inner body and one for the handler's: they belong together when their handlers are the same.  (Until 2026-12-27 only the piece with the same number counted: the
 * __finally was called when the inner __except began, and once more at its end.  Wine's own C++ runtime is built that way: LibreOffice ended at its start.) */
static BOOL is_unwind_target( const SCOPE_TABLE *table, ULONG scope, ULONG_PTR target )
{
    const ULONG handler = table->ScopeRecord[scope].HandlerAddress, jump = table->ScopeRecord[scope].JumpTarget;
    ULONG i;

    if (jump && target == jump) return TRUE;
    for (i = 0; i < table->Count; i++)
        if (target >= table->ScopeRecord[i].BeginAddress && target < table->ScopeRecord[i].EndAddress &&
            table->ScopeRecord[i].HandlerAddress == handler && table->ScopeRecord[i].JumpTarget == jump)
            return TRUE;
    return FALSE;
}

LONG __attribute__((cdecl)) __C_specific_handler(
    EXCEPTION_RECORD *rec, void *frame,
    CONTEXT *context, DISPATCHER_CONTEXT *dispatch)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "__C_specific_handler");
    DBG_ARG_HEX("rec", rec);
    DBG_SEP(); DBG_ARG_HEX("frame", frame);
    DBG_SEP(); DBG_ARG_HEX("context", context);
    DBG_SEP(); DBG_ARG_HEX("dispatch", dispatch);
    DBG_END_ARGS();
    const SCOPE_TABLE *table = (const SCOPE_TABLE *)dispatch->HandlerData;
    ULONG_PTR base = dispatch->ImageBase;
    ULONG_PTR pc = dispatch->ControlPc;
    unsigned int i;

    if (!table) return ExceptionContinueSearch;

    if (dispatch->ControlPcIsUnwound) pc -= 2;

    if (rec->ExceptionFlags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND)) {
        /* Phase 2: Unwind — call __finally handlers */
        for (i = dispatch->ScopeIndex; i < table->Count; i++) {
            if (pc < base + table->ScopeRecord[i].BeginAddress) continue;
            if (pc >= base + table->ScopeRecord[i].EndAddress) continue;
            if ((rec->ExceptionFlags & EXCEPTION_TARGET_UNWIND) && is_unwind_target(table, i, dispatch->TargetPc - base)) break;
            if (table->ScopeRecord[i].JumpTarget) continue; /* skip __except during unwind */

            /* Call __finally handler */
            dispatch->ScopeIndex = i + 1;
            filter_func_t finally_func = (filter_func_t)(base + table->ScopeRecord[i].HandlerAddress);
            finally_func((void *)(ULONG_PTR)TRUE, frame, (void *)finally_func,
                         dispatch->NonVolatileRegisters);
        }
    } else {
        /* Phase 1: Search — find matching __except handler */
        for (i = dispatch->ScopeIndex; i < table->Count; i++) {
            if (pc < base + table->ScopeRecord[i].BeginAddress) continue;
            if (pc >= base + table->ScopeRecord[i].EndAddress) continue;
            if (!table->ScopeRecord[i].JumpTarget) continue; /* skip __finally during search */

            if (table->ScopeRecord[i].HandlerAddress != (ULONG)EXCEPTION_EXECUTE_HANDLER) {
                /* Call filter function */
                EXCEPTION_POINTERS ptrs = { rec, context };
                filter_func_t filter = (filter_func_t)(base + table->ScopeRecord[i].HandlerAddress);
                LONG result = filter(&ptrs, frame, (void *)filter, dispatch->NonVolatileRegisters);
                switch (result) {
                case EXCEPTION_EXECUTE_HANDLER: break;
                case EXCEPTION_CONTINUE_SEARCH: continue;
                case -1: /* EXCEPTION_CONTINUE_EXECUTION */
                    return ExceptionContinueExecution;
                }
            }
            /* Found handler — unwind to __except target */
            RtlUnwindEx(frame, (char *)base + table->ScopeRecord[i].JumpTarget,
                        rec, (void *)(ULONG_PTR)rec->ExceptionCode,
                        dispatch->ContextRecord, dispatch->HistoryTable);
        }
    }
    return ExceptionContinueSearch;
}

/* =====================================================================
 * PRIO 2: LdrEnumerateLoadedModules — walk MyOS module list
 * ===================================================================== */

/* We use myos_get_module_handle + myos_get_module_filename to enumerate.
 * MyOS kernel has dll_list_head but it's not directly accessible from userland.
 * Instead, we use myos_dlsym-based approach to find modules.
 *
 * Wine's callback expects LDR_DATA_TABLE_ENTRY, which we fake minimally. */

typedef struct _UNICODE_STRING_S {
    USHORT Length;
    USHORT MaximumLength;
    WCHAR *Buffer;
} UNICODE_STRING_S;

typedef struct _LIST_ENTRY_S {
    struct _LIST_ENTRY_S *Flink;
    struct _LIST_ENTRY_S *Blink;
} LIST_ENTRY_S;
typedef struct _RTL_RANGE_MIN {
    unsigned long long Start;
    unsigned long long End;
    void *UserData;
    void *Owner;
    UCHAR Attributes;
    UCHAR Flags;
} RTL_RANGE_MIN;

typedef struct _RTL_RANGE_ENTRY_MIN {
    LIST_ENTRY_S Entry;
    RTL_RANGE_MIN Range;
} RTL_RANGE_ENTRY_MIN;

typedef struct _RTL_RANGE_LIST_MIN {
    LIST_ENTRY_S ListHead;
    ULONG Flags;
    ULONG Count;
    ULONG Stamp;
} RTL_RANGE_LIST_MIN;

typedef struct _RTL_HEAP_USAGE_MIN {
    ULONG Length;
    ULONG_PTR BytesAllocated;
    ULONG_PTR BytesCommitted;
    ULONG_PTR BytesReserved;
    ULONG_PTR BytesReservedMaximum;
    void *Entries;
    void *AddedEntries;
    void *RemovedEntries;
    ULONG_PTR Reserved[8];
} RTL_HEAP_USAGE_MIN;

/* Minimal LDR_DATA_TABLE_ENTRY — enough for Wine's callback */
typedef struct _LDR_DATA_TABLE_ENTRY_S {
    LIST_ENTRY_S  InLoadOrderLinks;
    LIST_ENTRY_S  InMemoryOrderLinks;
    LIST_ENTRY_S  InInitializationOrderLinks;
    void         *DllBase;
    void         *EntryPoint;
    ULONG         SizeOfImage;
    UNICODE_STRING_S FullDllName;
    UNICODE_STRING_S BaseDllName;
    ULONG         Flags;
    USHORT        LoadCount;
    USHORT        TlsIndex;
} LDR_DATA_TABLE_ENTRY_S;

typedef void (__attribute__((stdcall)) *LDRENUMPROC)(LDR_DATA_TABLE_ENTRY_S *, void *, BOOLEAN *);

NTSTATUS __attribute__((stdcall)) LdrEnumerateLoadedModules(
    ULONG Flags, void *CallbackFunction, PVOID Context)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrEnumerateLoadedModules");
    DBG_ARG_UINT("Flags", Flags);
    DBG_SEP(); DBG_ARG_HEX("CallbackFunction", CallbackFunction);
    DBG_SEP(); DBG_ARG_HEX("Context", Context);
    DBG_END_ARGS();
    LDRENUMPROC callback = (LDRENUMPROC)CallbackFunction;
    if (Flags || !callback) return STATUS_INVALID_PARAMETER;

    /* Known DLL names to enumerate (MyOS loads these) */
    static const char *known_dlls[] = {
        NULL,  /* Current EXE (handle = 0) */
        "ntdll.dll", "kernel32.dll", "kernelbase.dll", "msvcrt.dll",
        "user32.dll", "gdi32.dll", "advapi32.dll", "ws2_32.dll",
        "shell32.dll", "shlwapi.dll", "ole32.dll", "oleaut32.dll",
        "comctl32.dll", "comdlg32.dll", "version.dll", "winmm.dll",
        "myos.dll", "gui.dll", "tls.dll",
        NULL /* sentinel */
    };

    for (int idx = 0; known_dlls[idx] || idx == 0; idx++) {
        if (idx > 0 && !known_dlls[idx]) break;

        uint64_t base = myos_get_module_handle(known_dlls[idx]);
        if (!base) continue;

        char path_buf[256];
        int path_len = myos_get_module_filename(base, path_buf, sizeof(path_buf));
        if (path_len <= 0) continue;

        /* Convert to WCHAR for UNICODE_STRING */
        static WCHAR wpath[256];
        for (int j = 0; j < path_len && j < 255; j++)
            wpath[j] = (WCHAR)(unsigned char)path_buf[j];
        wpath[path_len < 255 ? path_len : 255] = 0;

        /* Extract base name */
        const char *bname = path_buf;
        for (int j = 0; j < path_len; j++)
            if (path_buf[j] == '\\' || path_buf[j] == '/')
                bname = &path_buf[j + 1];

        static WCHAR wbase[64];
        int blen = 0;
        while (bname[blen] && blen < 63) {
            wbase[blen] = (WCHAR)(unsigned char)bname[blen];
            blen++;
        }
        wbase[blen] = 0;

        /* Build a fake LDR_DATA_TABLE_ENTRY on stack */
        LDR_DATA_TABLE_ENTRY_S entry;
        memset(&entry, 0, sizeof(entry));
        entry.DllBase = (void *)(uintptr_t)base;
        entry.SizeOfImage = 0x10000; /* placeholder */
        entry.FullDllName.Buffer = wpath;
        entry.FullDllName.Length = (USHORT)(path_len * sizeof(WCHAR));
        entry.FullDllName.MaximumLength = sizeof(wpath);
        entry.BaseDllName.Buffer = wbase;
        entry.BaseDllName.Length = (USHORT)(blen * sizeof(WCHAR));
        entry.BaseDllName.MaximumLength = sizeof(wbase);
        entry.LoadCount = 1;

        BOOLEAN stop = FALSE;
        callback(&entry, Context, &stop);
        if (stop) break;
    }
    return STATUS_SUCCESS;
}

/* =====================================================================
 * PRIO 2: LdrProcessRelocationBlock — apply PE relocations
 * ===================================================================== */

void * __attribute__((stdcall)) LdrProcessRelocationBlock(
    void *page, ULONG count, USHORT *relocs, long long delta)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrProcessRelocationBlock");
    DBG_ARG_HEX("page", page);
    DBG_SEP(); DBG_ARG_UINT("count", count);
    DBG_SEP(); DBG_ARG_HEX("relocs", relocs);
    DBG_SEP(); DBG_ARG_HEX("delta", delta);
    DBG_END_ARGS();
    if (!page || !relocs) return NULL;

    while (count--) {
        USHORT offset = *relocs & 0xFFF;
        int type = *relocs >> 12;
        switch (type) {
        case IMAGE_REL_BASED_ABSOLUTE:
            break; /* padding, skip */
        case IMAGE_REL_BASED_HIGH:
            *(short *)((char *)page + offset) += (short)(delta >> 16);
            break;
        case IMAGE_REL_BASED_LOW:
            *(short *)((char *)page + offset) += (short)delta;
            break;
        case IMAGE_REL_BASED_HIGHLOW:
            *(int *)((char *)page + offset) += (int)delta;
            break;
        case IMAGE_REL_BASED_DIR64:
            *(INT_PTR *)((char *)page + offset) += (INT_PTR)delta;
            break;
        default:
            return NULL; /* unsupported relocation type */
        }
        relocs++;
    }
    return (void *)relocs; /* return address of next block */
}

/* =====================================================================
 * PRIO 2: NtQueueApcThreadEx — queue APC to thread via signal
 * ===================================================================== */

/* APC queue — linked list, no fixed limit. Protected by a coarse user-space
 * critical section (single-threaded per NT sync path). */
#define APC_RESERVE_HANDLE_BASE 0x2a000000
#define APC_RESERVE_INITIAL_SLOTS 32
#define APC_RESERVE_TYPE_USER_APC 0
#define APC_RESERVE_TYPE_IO_COMPLETION 1
#define APC_FLAG_SPECIAL_USER_APC 0x00000001u
#define APC_FLAG_CALLBACK_DATA_CONTEXT 0x00010000u

typedef struct apc_reserve_slot {
    UCHAR allocated;
    UCHAR type;
    USHORT queued_refs;
} apc_reserve_slot_t;

typedef struct apc_entry {
    struct apc_entry *next;
    void *routine;
    ULONG_PTR arg1, arg2, arg3;
    ULONG flags;
    int reserve_slot;
} apc_entry_t;

typedef struct apc_queue {
    struct apc_queue *next;
    int tid;
    int event_id;
    int wait_handle;
    apc_entry_t *head;
    apc_entry_t *tail;
} apc_queue_t;

static apc_queue_t *apc_queues = NULL;
static apc_reserve_slot_t *apc_reserve_slots;
static int apc_reserve_capacity;
static volatile LONG apc_lock = 0;

extern int ntdll_myos_resolve_thread_handle(HANDLE handle, int *tid_out);

static int apc_reserve_slot_from_handle(HANDLE handle)
{
    uintptr_t value = (uintptr_t)handle;
    int slot;

    if (value < APC_RESERVE_HANDLE_BASE || value - APC_RESERVE_HANDLE_BASE >= MYOS_NTH_BIG_STRIDE) return -1;
    slot = (int)((value - APC_RESERVE_HANDLE_BASE) >> 2);   /* + (slot << 2), tag bits ignored */
    if (slot < 0 || slot >= apc_reserve_capacity) return -1;
    return slot;
}

static int apc_reserve_ensure_slot(int slot)
{
    int new_capacity;
    apc_reserve_slot_t *new_slots;

    if (slot < 0) return 0;
    if (slot < apc_reserve_capacity) return 1;
    new_capacity = apc_reserve_capacity ? apc_reserve_capacity : APC_RESERVE_INITIAL_SLOTS;
    while (new_capacity <= slot)
    {
        if (new_capacity > 0x40000000) return 0;
        new_capacity *= 2;
    }
    new_slots = (apc_reserve_slot_t *)myos_alloc((uint32_t)((size_t)new_capacity * sizeof(*new_slots)));
    if (!new_slots) return 0;
    memset(new_slots, 0, (size_t)new_capacity * sizeof(*new_slots));
    if (apc_reserve_slots && apc_reserve_capacity > 0)
    {
        memcpy(new_slots, apc_reserve_slots, (size_t)apc_reserve_capacity * sizeof(*new_slots));
        myos_free(apc_reserve_slots);
    }
    apc_reserve_slots = new_slots;
    apc_reserve_capacity = new_capacity;
    return 1;
}

static void apc_lock_acquire(void)
{
    while (__sync_lock_test_and_set(&apc_lock, 1)) myos_task_yield();
}

static void apc_lock_release(void)
{
    __sync_lock_release(&apc_lock);
}

static int apc_current_tid(void)
{
    int tid = myos_thread_self();
    return tid > 0 ? tid : (int)myos_get_pid();
}

static void apc_reserve_release_slot(int slot)
{
    if (slot < 0 || slot >= apc_reserve_capacity) return;

    apc_lock_acquire();
    if (apc_reserve_slots[slot].queued_refs) apc_reserve_slots[slot].queued_refs--;
    if (!apc_reserve_slots[slot].allocated && !apc_reserve_slots[slot].queued_refs)
        apc_reserve_slots[slot].type = 0;
    apc_lock_release();
}

static NTSTATUS apc_reserve_acquire_for_user_apc(HANDLE reserve_handle, int *slot_out)
{
    intptr_t value = (intptr_t)reserve_handle;
    int slot;

    if (slot_out) *slot_out = -1;
    if (!reserve_handle) return STATUS_SUCCESS;

    slot = apc_reserve_slot_from_handle(reserve_handle);
    if (slot >= 0)
    {
        NTSTATUS status = STATUS_SUCCESS;

        apc_lock_acquire();
        if (!apc_reserve_slots[slot].allocated)
            status = STATUS_INVALID_HANDLE;
        else if (apc_reserve_slots[slot].type != APC_RESERVE_TYPE_USER_APC)
            status = STATUS_OBJECT_TYPE_MISMATCH;
        else if (apc_reserve_slots[slot].queued_refs)
            status = STATUS_INVALID_PARAMETER_2;
        else
            apc_reserve_slots[slot].queued_refs = 1;
        apc_lock_release();

        if (status == STATUS_SUCCESS && slot_out) *slot_out = slot;
        return status;
    }

    if (value == -1 || value == -2) return STATUS_OBJECT_TYPE_MISMATCH;
    if (value > 0 && myos_handle_get_type((int)value) != 0) return STATUS_OBJECT_TYPE_MISMATCH;
    return STATUS_INVALID_HANDLE;
}

static apc_queue_t *apc_find_queue_nolock(int tid)
{
    for (apc_queue_t *q = apc_queues; q; q = q->next) {
        if (q->tid == tid) return q;
    }
    return NULL;
}

static apc_queue_t *apc_get_queue(int tid, int create)
{
    apc_queue_t *queue;

    if (tid <= 0) return NULL;

    apc_lock_acquire();
    queue = apc_find_queue_nolock(tid);
    if (!queue && create) {
        int event_id = myos_event_create(0, 0);
        if (event_id >= 0) {
            queue = (apc_queue_t *)myos_alloc(sizeof(*queue));
            if (queue) {
                memset(queue, 0, sizeof(*queue));
                queue->tid = tid;
                queue->event_id = event_id;
                queue->wait_handle = myos_handle_wrap(MYOS_HANDLE_TYPE_EVENT, event_id);
                queue->next = apc_queues;
                apc_queues = queue;
            }
        }
    }
    apc_lock_release();
    return queue;
}

int ntdll_myos_get_apc_wait_handle(void)
{
    apc_queue_t *queue = apc_get_queue(apc_current_tid(), 1);
    return queue ? queue->wait_handle : -1;
}

/* Fire all queued APCs inline. Called from alertable waits when the thread
 * is about to block (or immediately returns) with pending user APCs. */
void ntdll_myos_deliver_pending_apcs(void)
{
    typedef void (__attribute__((stdcall)) *apc_func_t)(ULONG_PTR, ULONG_PTR, ULONG_PTR);
    apc_entry_t *head = NULL;
    apc_queue_t *queue = apc_get_queue(apc_current_tid(), 0);

    if (!queue) return;

    apc_lock_acquire();
    head = queue->head;
    queue->head = NULL;
    queue->tail = NULL;
    apc_lock_release();

    while (head) {
        apc_entry_t *e = head;
        head = e->next;
        if (e->flags & APC_FLAG_CALLBACK_DATA_CONTEXT)
        {
            CONTEXT context;
            APC_CALLBACK_DATA data;

            memset(&context, 0, sizeof(context));
            memset(&data, 0, sizeof(data));
            RtlCaptureContext(&context);
            data.Parameter = e->arg2;
            data.ContextRecord = &context;
            ((apc_func_t)e->routine)(e->arg1, (ULONG_PTR)&data, e->arg3);
        }
        else
        {
            /* Like the kernel's KiUserApcDispatcher the routine also gets the context it
             * interrupted, as a fourth argument (a plain three-argument routine ignores
             * it).  wow64.dll's Wow64ApcRoutine needs it: it runs the 32-bit APC in a
             * nested simulation, and when the 32-bit side is done (its NtContinue) wow64
             * leaves through NtContinue(this context) - which lands right behind
             * RtlCaptureContext below, with `called` set.  Without it NtContinue got
             * whatever was in the register (SumatraPDF 32-bit: its file watcher thread
             * died on the first queued APC, stack pointer 0). */
            typedef void (__attribute__((stdcall)) *apc_func4_t)(ULONG_PTR, ULONG_PTR, ULONG_PTR, CONTEXT *);
            volatile int called = 0;
            CONTEXT *context = (CONTEXT *)myos_alloc(sizeof(CONTEXT));

            if (context)
            {
                memset(context, 0, sizeof(*context));
                RtlCaptureContext(context);
                if (!called)
                {
                    called = 1;
                    ((apc_func4_t)e->routine)(e->arg1, e->arg2, e->arg3, context);
                }
                myos_free(context);
            }
            else ((apc_func_t)e->routine)(e->arg1, e->arg2, e->arg3);
        }
        if (e->reserve_slot >= 0) apc_reserve_release_slot(e->reserve_slot);
        myos_free(e);
    }
    if (queue->event_id >= 0) myos_event_reset(queue->event_id);
}

int ntdll_myos_has_pending_apc(void)
{
    apc_queue_t *queue = apc_get_queue(apc_current_tid(), 0);
    return queue && queue->head != NULL;
}

/* A user APC for a thread of this process named by its thread id: I/O that a helper thread
 * finishes for the thread that issued it (ntdll_myos_afd.c).  The completion routine belongs to
 * the issuer; NtQueueApcThreadEx with the current-thread pseudo handle queued it to the helper. */
NTSTATUS ntdll_myos_queue_user_apc_tid(int tid, void *routine, PVOID arg1, PVOID arg2, PVOID arg3)
{
    apc_queue_t *queue;
    apc_entry_t *e;

    if (!routine || tid <= 0) return STATUS_INVALID_PARAMETER;
    if (!myos_task_alive((uint32_t)tid)) return STATUS_INVALID_CID;   /* the issuer has ended */
    queue = apc_get_queue(tid, 1);
    if (!queue || queue->wait_handle < 0) return STATUS_NO_MEMORY;
    e = (apc_entry_t *)myos_alloc(sizeof(*e));
    if (!e) return STATUS_NO_MEMORY;
    e->routine = routine;
    e->arg1 = (ULONG_PTR)arg1;
    e->arg2 = (ULONG_PTR)arg2;
    e->arg3 = (ULONG_PTR)arg3;
    e->flags = 0;
    e->reserve_slot = -1;
    e->next = NULL;
    apc_lock_acquire();
    if (!queue->head) {
        queue->head = e;
        queue->tail = e;
    } else {
        queue->tail->next = e;
        queue->tail = e;
    }
    apc_lock_release();
    if (queue->event_id >= 0) myos_event_set(queue->event_id);
    return STATUS_SUCCESS;
}

NTSTATUS ntdll_myos_queue_apc_thread_ex2_internal(
    HANDLE ThreadHandle, HANDLE ReserveHandle, ULONG Flags, void *ApcRoutine,
    PVOID SystemArgument1, PVOID SystemArgument2, PVOID SystemArgument3)
{
    int tid = 0;
    int reserve_slot = -1;
    apc_queue_t *queue;
    apc_entry_t *e;
    NTSTATUS status;

    if (Flags & ~(APC_FLAG_SPECIAL_USER_APC | APC_FLAG_CALLBACK_DATA_CONTEXT))
        return STATUS_INVALID_PARAMETER;
    if (!ApcRoutine) return STATUS_INVALID_PARAMETER;
    status = apc_reserve_acquire_for_user_apc(ReserveHandle, &reserve_slot);
    if (status != STATUS_SUCCESS) return status;
    if (!ntdll_myos_resolve_thread_handle(ThreadHandle, &tid))
    {
        if (reserve_slot >= 0) apc_reserve_release_slot(reserve_slot);
        return STATUS_INVALID_HANDLE;
    }
    if (!myos_task_alive((uint32_t)tid))
    {
        if (reserve_slot >= 0) apc_reserve_release_slot(reserve_slot);
        return STATUS_INVALID_CID;
    }

    queue = apc_get_queue(tid, 1);
    if (!queue || queue->wait_handle < 0)
    {
        if (reserve_slot >= 0) apc_reserve_release_slot(reserve_slot);
        return STATUS_NO_MEMORY;
    }

    e = (apc_entry_t *)myos_alloc(sizeof(*e));
    if (!e)
    {
        if (reserve_slot >= 0) apc_reserve_release_slot(reserve_slot);
        return STATUS_NO_MEMORY;
    }
    e->routine = ApcRoutine;
    e->arg1 = (ULONG_PTR)SystemArgument1;
    e->arg2 = (ULONG_PTR)SystemArgument2;
    e->arg3 = (ULONG_PTR)SystemArgument3;
    e->flags = Flags;
    e->reserve_slot = reserve_slot;
    e->next = NULL;

    apc_lock_acquire();
    if (!queue->head) {
        queue->head = e;
        queue->tail = e;
    } else {
        queue->tail->next = e;
        queue->tail = e;
    }
    apc_lock_release();

    if (queue->event_id >= 0) myos_event_set(queue->event_id);
    return STATUS_SUCCESS;
}

NTSTATUS __attribute__((stdcall)) NtQueueApcThreadEx(
    HANDLE ThreadHandle, HANDLE ReserveHandle, void *ApcRoutine,
    PVOID SystemArgument1, PVOID SystemArgument2, PVOID SystemArgument3)
{
    ULONG flags = (ULONG)((ULONG_PTR)ReserveHandle & (ULONG_PTR)3);

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtQueueApcThreadEx");
    DBG_ARG_HEX("ThreadHandle", ThreadHandle);
    DBG_SEP(); DBG_ARG_HEX("ReserveHandle", ReserveHandle);
    DBG_SEP(); DBG_ARG_HEX("ApcRoutine", ApcRoutine);
    DBG_END_ARGS();

    ReserveHandle = (HANDLE)((ULONG_PTR)ReserveHandle & ~(ULONG_PTR)3);
    return ntdll_myos_queue_apc_thread_ex2_internal(ThreadHandle, ReserveHandle, flags,
                                                    ApcRoutine, SystemArgument1,
                                                    SystemArgument2, SystemArgument3);
}

/* =====================================================================
 * PRIO 2: _swprintf — forward to Wine's NTDLL sprintf implementation
 * ===================================================================== */

extern int __attribute__((cdecl)) _vswprintf(WCHAR *str, const WCHAR *format, __builtin_va_list args);

int __attribute__((cdecl)) _swprintf(WCHAR *str, const WCHAR *format, ...) {
    __builtin_va_list args;
    __builtin_va_start(args, format);
    int ret = _vswprintf(str, format, args);
    __builtin_va_end(args);
    return ret;
}

/* =====================================================================
 * PRIO 3: NtCreateThread / NtCreateProcessEx — legacy wrappers
 * ===================================================================== */

#define THREAD_CREATE_FLAGS_CREATE_SUSPENDED 0x00000001
#define PS_ATTRIBUTE_THREAD   0x00010000
#define PS_ATTRIBUTE_INPUT    0x00020000
#define PS_ATTRIBUTE_CLIENT_ID (3 | PS_ATTRIBUTE_THREAD)

typedef struct {
    HANDLE UniqueProcess;
    HANDLE UniqueThread;
} myos_client_id_t;

typedef struct {
    ULONG_PTR Attribute;
    size_t    Size;
    void     *ValuePtr;
    size_t   *ReturnLength;
} myos_ps_attribute_t;

typedef struct {
    size_t TotalLength;
    myos_ps_attribute_t Attributes[1];
} myos_ps_attribute_list_t;

typedef struct {
    USHORT Length;
    USHORT MaximumLength;
    WCHAR *Buffer;
} myos_ps_unicode_string_t;

typedef struct {
    ULONG MaximumLength;
    ULONG Length;
    ULONG Flags;
    ULONG DebugFlags;
    HANDLE ConsoleHandle;
    ULONG ConsoleFlags;
    HANDLE StandardInput;
    HANDLE StandardOutput;
    HANDLE StandardError;
    myos_ps_unicode_string_t CurrentDirectory_DosPath;
    HANDLE CurrentDirectory_Handle;
    myos_ps_unicode_string_t DllPath;
    myos_ps_unicode_string_t ImagePathName;
    myos_ps_unicode_string_t CommandLine;
} myos_rtl_user_process_parameters_t;

extern NTSTATUS __attribute__((stdcall)) NtCreateThreadEx(
    HANDLE *ThreadHandle, ACCESS_MASK DesiredAccess, void *ObjectAttributes,
    HANDLE ProcessHandle, void *StartRoutine, void *Parameter, ULONG CreateFlags,
    size_t ZeroBits, size_t StackSize, size_t MaximumStackSize, void *AttributeList);
extern NTSTATUS __attribute__((stdcall)) NtCreateUserProcess(
    HANDLE *ProcessHandle, HANDLE *ThreadHandle, ACCESS_MASK ProcessDesiredAccess,
    ACCESS_MASK ThreadDesiredAccess, void *ProcessObjectAttributes,
    void *ThreadObjectAttributes, ULONG ProcessFlags, ULONG ThreadFlags,
    void *ProcessParameters, void *CreateInfo, void *AttributeList);
extern NTSTATUS __attribute__((stdcall)) NtClose(HANDLE Handle);
extern int ntdll_get_section_handle_path(HANDLE handle, char *out, size_t out_len);

NTSTATUS __attribute__((stdcall)) NtCreateThread(
    HANDLE *ThreadHandle, ACCESS_MASK DesiredAccess, void *ObjectAttributes,
    HANDLE ProcessHandle, void *ClientId, void *ThreadContext,
    void *InitialTeb, BOOLEAN CreateSuspended)
{
    myos_ps_attribute_list_t attr_list;
    myos_client_id_t client_id;
    uint64_t *ctx_regs;
    void *start_routine;
    void *start_param;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtCreateThread");
    DBG_ARG_HEX("ThreadHandle", ThreadHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_HEX("ClientId", ClientId);
    DBG_SEP(); DBG_ARG_HEX("ThreadContext", ThreadContext);
    DBG_SEP(); DBG_ARG_HEX("InitialTeb", InitialTeb);
    DBG_SEP(); DBG_ARG_UINT("CreateSuspended", CreateSuspended);
    DBG_END_ARGS();
    (void)InitialTeb;

    if (!ThreadHandle || !ThreadContext) return STATUS_INVALID_PARAMETER;

    ctx_regs = (uint64_t *)ThreadContext;
    start_routine = (void *)ctx_regs[0x80 / 8];
    start_param = (void *)ctx_regs[0x88 / 8];

    memset(&attr_list, 0, sizeof(attr_list));
    memset(&client_id, 0, sizeof(client_id));
    attr_list.TotalLength = sizeof(attr_list);
    attr_list.Attributes[0].Attribute = PS_ATTRIBUTE_CLIENT_ID;
    attr_list.Attributes[0].Size = sizeof(client_id);
    attr_list.Attributes[0].ValuePtr = &client_id;

    NTSTATUS status = NtCreateThreadEx(ThreadHandle, DesiredAccess, ObjectAttributes,
                                       ProcessHandle, start_routine, start_param,
                                       CreateSuspended ? THREAD_CREATE_FLAGS_CREATE_SUSPENDED : 0,
                                       0, 0, 0,
                                       ClientId ? &attr_list : NULL);
    if (!status && ClientId) memcpy(ClientId, &client_id, sizeof(client_id));
    return status;
}

NTSTATUS __attribute__((stdcall)) NtCreateProcessEx(
    HANDLE *ProcessHandle, ACCESS_MASK DesiredAccess, void *ObjectAttributes,
    HANDLE ParentProcess, ULONG Flags, HANDLE SectionHandle,
    HANDLE DebugPort, HANDLE ExceptionPort, ULONG unused)
{
    myos_rtl_user_process_parameters_t params;
    myos_ps_unicode_string_t image_name;
    char path[512];
    WCHAR wpath[512];
    HANDLE thread_handle = NULL;
    NTSTATUS status;
    size_t wlen = 0;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtCreateProcessEx");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_HEX("ParentProcess", ParentProcess);
    DBG_SEP(); DBG_ARG_UINT("Flags", Flags);
    DBG_SEP(); DBG_ARG_HEX("SectionHandle", SectionHandle);
    DBG_SEP(); DBG_ARG_HEX("DebugPort", DebugPort);
    DBG_SEP(); DBG_ARG_HEX("ExceptionPort", ExceptionPort);
    DBG_SEP(); DBG_ARG_UINT("unused", unused);
    DBG_END_ARGS();
    (void)ParentProcess; (void)DebugPort; (void)ExceptionPort; (void)unused;

    if (!ProcessHandle) return STATUS_INVALID_PARAMETER;
    if (ntdll_get_section_handle_path(SectionHandle, path, sizeof(path)) < 0)
        return STATUS_INVALID_HANDLE;

    memset(&params, 0, sizeof(params));
    memset(&image_name, 0, sizeof(image_name));
    while (path[wlen] && wlen + 1 < sizeof(wpath) / sizeof(wpath[0])) {
        wpath[wlen] = (WCHAR)(unsigned char)path[wlen];
        wlen++;
    }
    wpath[wlen] = 0;

    image_name.Length = (USHORT)(wlen * sizeof(WCHAR));
    image_name.MaximumLength = (USHORT)((wlen + 1) * sizeof(WCHAR));
    image_name.Buffer = wpath;

    params.ImagePathName = image_name;
    params.CommandLine = image_name;

    status = NtCreateUserProcess(ProcessHandle, &thread_handle, DesiredAccess, 0,
                                 ObjectAttributes, NULL, Flags,
                                 (Flags & 0x00000200) ? THREAD_CREATE_FLAGS_CREATE_SUSPENDED : 0,
                                 &params, NULL, NULL);
    if (!status && thread_handle) NtClose(thread_handle);
    return status;
}

/* =====================================================================
 * "Sicher als Stub" — now with better implementations
 * ===================================================================== */

/* NtAccessCheckByTypeAndAuditAlarm — security audit (always grant) */
NTSTATUS __attribute__((stdcall)) NtAccessCheckByTypeAndAuditAlarm(
    void *SubsystemName, HANDLE HandleId, void *ObjectTypeName,
    void *ObjectName, void *SecurityDescriptor, void *PrincipalSelfSid,
    ACCESS_MASK DesiredAccess, ULONG AuditType, ULONG Flags,
    void *ObjectTypeList, ULONG ObjectTypeListLength,
    void *GenericMapping, BOOLEAN ObjectCreation, ACCESS_MASK *GrantedAccess,
    BOOLEAN *AccessStatus, BOOLEAN *GenerateOnClose)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtAccessCheckByTypeAndAuditAlarm");
    DBG_ARG_HEX("SubsystemName", SubsystemName);
    DBG_SEP(); DBG_ARG_HEX("HandleId", HandleId);
    DBG_SEP(); DBG_ARG_HEX("ObjectTypeName", ObjectTypeName);
    DBG_SEP(); DBG_ARG_HEX("ObjectName", ObjectName);
    DBG_SEP(); DBG_ARG_HEX("SecurityDescriptor", SecurityDescriptor);
    DBG_SEP(); DBG_ARG_HEX("PrincipalSelfSid", PrincipalSelfSid);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_UINT("AuditType", AuditType);
    DBG_SEP(); DBG_ARG_UINT("Flags", Flags);
    DBG_SEP(); DBG_ARG_HEX("ObjectTypeList", ObjectTypeList);
    DBG_SEP(); DBG_ARG_UINT("ObjectTypeListLength", ObjectTypeListLength);
    DBG_SEP(); DBG_ARG_HEX("GenericMapping", GenericMapping);
    DBG_SEP(); DBG_ARG_UINT("ObjectCreation", ObjectCreation);
    DBG_SEP(); DBG_ARG_HEX("GrantedAccess", GrantedAccess);
    DBG_SEP(); DBG_ARG_HEX("AccessStatus", AccessStatus);
    DBG_SEP(); DBG_ARG_HEX("GenerateOnClose", GenerateOnClose);
    DBG_END_ARGS();
    (void)SubsystemName; (void)HandleId; (void)ObjectTypeName; (void)ObjectName;
    (void)SecurityDescriptor; (void)PrincipalSelfSid; (void)AuditType; (void)Flags;
    (void)ObjectTypeList; (void)ObjectTypeListLength; (void)GenericMapping;
    (void)ObjectCreation;
    if (GrantedAccess) *GrantedAccess = DesiredAccess;
    if (AccessStatus) *AccessStatus = TRUE;
    if (GenerateOnClose) *GenerateOnClose = FALSE;
    return STATUS_SUCCESS;
}

/* NtAllocateReserveObject — reserve object for APC */
NTSTATUS __attribute__((stdcall)) NtAllocateReserveObject(
    HANDLE *ReserveHandle, void *ObjectAttributes, ULONG Type)
{
    int slot = -1;

    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtAllocateReserveObject");
    DBG_ARG_HEX("ReserveHandle", ReserveHandle);
    DBG_SEP(); DBG_ARG_HEX("ObjectAttributes", ObjectAttributes);
    DBG_SEP(); DBG_ARG_UINT("Type", Type);
    DBG_END_ARGS();
    (void)ObjectAttributes;

    if (!ReserveHandle) return STATUS_INVALID_PARAMETER;
    if (Type != APC_RESERVE_TYPE_USER_APC && Type != APC_RESERVE_TYPE_IO_COMPLETION)
        return STATUS_INVALID_PARAMETER;

    apc_lock_acquire();
    for (int i = 0;; ++i)
    {
        if (!apc_reserve_ensure_slot(i)) break;
        if (!apc_reserve_slots[i].allocated && !apc_reserve_slots[i].queued_refs)
        {
            apc_reserve_slots[i].allocated = 1;
            apc_reserve_slots[i].type = (UCHAR)Type;
            apc_reserve_slots[i].queued_refs = 0;
            slot = i;
            break;
        }
    }
    apc_lock_release();

    if (slot < 0) return STATUS_NO_MEMORY;
    *ReserveHandle = (HANDLE)myos_nth_make(APC_RESERVE_HANDLE_BASE, (uint32_t)slot);
    return STATUS_SUCCESS;
}

NTSTATUS ntdll_myos_apc_reserve_close_handle(HANDLE ReserveHandle)
{
    int slot = apc_reserve_slot_from_handle(ReserveHandle);

    if (slot < 0) return STATUS_INVALID_HANDLE;

    apc_lock_acquire();
    if (!apc_reserve_slots[slot].allocated && !apc_reserve_slots[slot].queued_refs)
    {
        apc_lock_release();
        return STATUS_INVALID_HANDLE;
    }
    apc_reserve_slots[slot].allocated = 0;
    if (!apc_reserve_slots[slot].queued_refs) apc_reserve_slots[slot].type = 0;
    apc_lock_release();
    return STATUS_SUCCESS;
}

/* NtAllocateUuids — generate UUIDs */
NTSTATUS __attribute__((stdcall)) NtAllocateUuids(
    void *Time, ULONG *Range, ULONG *Sequence, unsigned char *Seed)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtAllocateUuids");
    DBG_ARG_HEX("Time", Time);
    DBG_SEP(); DBG_ARG_HEX("Range", Range);
    DBG_SEP(); DBG_ARG_HEX("Sequence", Sequence);
    DBG_SEP(); DBG_ARG_HEX("Seed", Seed);
    DBG_END_ARGS();
    static volatile long uuid_counter = 1;
    long val = __sync_fetch_and_add(&uuid_counter, 1);

    if (Time) {
        /* LARGE_INTEGER — return fake timestamp */
        int64_t *t = (int64_t *)Time;
        *t = 0x01D0000000000000LL + val * 10000;
    }
    if (Range) *Range = 0x10000;
    if (Sequence) *Sequence = (ULONG)(val & 0x3FFF);
    if (Seed) {
        Seed[0] = 0x00; Seed[1] = 0x11; Seed[2] = 0x22;
        Seed[3] = 0x33; Seed[4] = 0x44; Seed[5] = 0x55;
    }
    return STATUS_SUCCESS;
}

STUB_SUCCESS(NtCloseObjectAuditAlarm)

NTSTATUS __attribute__((stdcall)) NtGetNextProcess(
    HANDLE ProcessHandle, ACCESS_MASK DesiredAccess, ULONG HandleAttributes,
    ULONG Flags, HANDLE *NewProcessHandle)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtGetNextProcess");
    DBG_ARG_HEX("ProcessHandle", ProcessHandle);
    DBG_SEP(); DBG_ARG_UINT("DesiredAccess", DesiredAccess);
    DBG_SEP(); DBG_ARG_UINT("HandleAttributes", HandleAttributes);
    DBG_SEP(); DBG_ARG_UINT("Flags", Flags);
    DBG_SEP(); DBG_ARG_HEX("NewProcessHandle", NewProcessHandle);
    DBG_END_ARGS();
    (void)ProcessHandle; (void)DesiredAccess; (void)HandleAttributes; (void)Flags;
    if (NewProcessHandle) *NewProcessHandle = NULL;
    return STATUS_NO_MORE_ENTRIES;
}

/* NtImpersonateClientOfPort — see ntdll_myos_port.c */
STUB_SUCCESS(NtMakePermanentObject)
NTSTATUS __attribute__((stdcall)) NtQuerySystemEnvironmentValue(
    UNICODE_STRING_S *VariableName, WCHAR *VariableValue, ULONG ValueLength, ULONG *ReturnLength)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtQuerySystemEnvironmentValue");
    DBG_ARG_HEX("VariableName", VariableName);
    DBG_SEP(); DBG_ARG_WSTR("VariableValue", VariableValue);
    DBG_SEP(); DBG_ARG_UINT("ValueLength", ValueLength);
    DBG_SEP(); DBG_ARG_HEX("ReturnLength", ReturnLength);
    DBG_END_ARGS();
    if (!VariableName || !VariableName->Buffer) return STATUS_INVALID_PARAMETER;
    if (VariableValue && ValueLength >= sizeof(WCHAR)) VariableValue[0] = 0;
    if (ReturnLength) *ReturnLength = 0;
    return STATUS_VARIABLE_NOT_FOUND;
}

NTSTATUS __attribute__((stdcall)) NtQuerySystemEnvironmentValueEx(
    UNICODE_STRING_S *VariableName, void *VendorGuid, void *Value, ULONG *ValueLength, ULONG *Attributes)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtQuerySystemEnvironmentValueEx");
    DBG_ARG_HEX("VariableName", VariableName);
    DBG_SEP(); DBG_ARG_HEX("VendorGuid", VendorGuid);
    DBG_SEP(); DBG_ARG_HEX("Value", Value);
    DBG_SEP(); DBG_ARG_HEX("ValueLength", ValueLength);
    DBG_SEP(); DBG_ARG_HEX("Attributes", Attributes);
    DBG_END_ARGS();
    (void)VendorGuid;
    if (!VariableName || !VariableName->Buffer || !ValueLength) return STATUS_INVALID_PARAMETER;
    if (Value && *ValueLength) ((unsigned char *)Value)[0] = 0;
    *ValueLength = 0;
    if (Attributes) *Attributes = 0;
    return STATUS_VARIABLE_NOT_FOUND;
}

/* NtReadRequestData / NtWriteRequestData / NtReplyWaitReceivePortEx — see ntdll_myos_port.c */

/* NtResumeProcess — see ntdll_myos_stubs.c (Tier 2) */

/* NtSetEventBoostPriority: ntdll_myos_sync.c */

/* NtSetIoCompletionEx — extended IOCP: forward to NtSetIoCompletion */
NTSTATUS __attribute__((stdcall)) NtSetIoCompletionEx(
    HANDLE CompletionPort, HANDLE CompletionReserve, ULONG_PTR KeyContext,
    ULONG_PTR ApcContext, NTSTATUS IoStatus, ULONG_PTR IoStatusInformation)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtSetIoCompletionEx");
    DBG_ARG_HEX("CompletionPort", CompletionPort);
    DBG_SEP(); DBG_ARG_HEX("CompletionReserve", CompletionReserve);
    DBG_SEP(); DBG_ARG_UINT("KeyContext", KeyContext);
    DBG_SEP(); DBG_ARG_UINT("ApcContext", ApcContext);
    DBG_SEP(); DBG_ARG_INT("IoStatus", IoStatus);
    DBG_SEP(); DBG_ARG_UINT("IoStatusInformation", IoStatusInformation);
    DBG_END_ARGS();
    (void)CompletionReserve;
    extern NTSTATUS __attribute__((stdcall)) NtSetIoCompletion(
        HANDLE, ULONG_PTR, ULONG_PTR, NTSTATUS, ULONG_PTR);
    return NtSetIoCompletion(CompletionPort, KeyContext, ApcContext,
                              IoStatus, IoStatusInformation);
}

NTSTATUS __attribute__((stdcall)) NtSetThreadExecutionState(ULONG NewFlags, ULONG *PreviousFlags) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtSetThreadExecutionState"); DBG_ARG_UINT("NewFlags", NewFlags); DBG_SEP(); DBG_ARG_HEX("PreviousFlags", PreviousFlags); DBG_END_ARGS();
    static ULONG current_flags = 0;
    if (PreviousFlags) *PreviousFlags = current_flags;
    current_flags = NewFlags;
    return STATUS_SUCCESS;
}

/* NtWorkerFactoryWorkerReady — worker factory (Wine threadpool internal) */
STUB_SUCCESS(NtWorkerFactoryWorkerReady)

/* NtWow64* — not applicable on x86_64 */
STUB_NT(NtWow64AllocateVirtualMemory64)
STUB_NT(NtWow64GetNativeSystemInformation)

NTSTATUS __attribute__((stdcall)) NtWow64IsProcessorFeaturePresent(ULONG Feature) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtWow64IsProcessorFeaturePresent"); DBG_ARG_UINT("Feature", Feature); DBG_END_ARGS();
    (void)Feature;
    return FALSE;
}

STUB_NT(NtWow64QueryInformationProcess64)
STUB_NT(NtWow64ReadVirtualMemory64)
STUB_NT(NtWow64WriteVirtualMemory64)

/* NtApphelpCacheControl — app compatibility cache */
STUB_SUCCESS(NtApphelpCacheControl)

/* NtMapUserPhysicalPagesScatter — AWE (Address Windowing Extensions) */
STUB_NT(NtMapUserPhysicalPagesScatter)

/* NtTraceEvent — ETW event tracing */
STUB_SUCCESS(NtTraceEvent)

NTSTATUS __attribute__((stdcall)) NtWaitForMultipleObjects32(
    ULONG Count, void *Handles, ULONG WaitType, BOOLEAN Alertable, void *Timeout)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "NtWaitForMultipleObjects32");
    DBG_ARG_UINT("Count", Count);
    DBG_SEP(); DBG_ARG_HEX("Handles", Handles);
    DBG_SEP(); DBG_ARG_UINT("WaitType", WaitType);
    DBG_SEP(); DBG_ARG_UINT("Alertable", Alertable);
    DBG_SEP(); DBG_ARG_HEX("Timeout", Timeout);
    DBG_END_ARGS();
    extern NTSTATUS __attribute__((stdcall)) NtWaitForMultipleObjects(
        ULONG, void *, ULONG, BOOLEAN, void *);
    return NtWaitForMultipleObjects(Count, Handles, WaitType, Alertable, Timeout);
}

/* NtSuspendProcess — see ntdll_myos_stubs.c (Tier 2) */

/* =====================================================================
 * Ldr* functions
 * ===================================================================== */

NTSTATUS __attribute__((stdcall)) LdrGetDllDirectory(void *DllDirectory) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrGetDllDirectory"); DBG_ARG_HEX("DllDirectory", DllDirectory); DBG_END_ARGS();
    typedef struct { USHORT Length; USHORT MaximumLength; WCHAR *Buffer; } USTR;
    USTR *ustr = (USTR *)DllDirectory;
    if (ustr) { ustr->Length = 0; if (ustr->Buffer) ustr->Buffer[0] = 0; }
    return STATUS_SUCCESS;
}

NTSTATUS __attribute__((stdcall)) LdrSetDllDirectory(void *DllDirectory) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrSetDllDirectory"); DBG_ARG_HEX("DllDirectory", DllDirectory); DBG_END_ARGS();
    (void)DllDirectory;
    return STATUS_SUCCESS;
}

NTSTATUS __attribute__((stdcall)) LdrQueryImageFileExecutionOptions(
    void *ImagePathName, const WCHAR *OptionName, ULONG Type,
    PVOID Buffer, ULONG BufferSize, ULONG *ResultSize)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrQueryImageFileExecutionOptions");
    DBG_ARG_HEX("ImagePathName", ImagePathName);
    DBG_SEP(); DBG_ARG_WSTR("OptionName", OptionName);
    DBG_SEP(); DBG_ARG_UINT("Type", Type);
    DBG_SEP(); DBG_ARG_HEX("Buffer", Buffer);
    DBG_SEP(); DBG_ARG_UINT("BufferSize", BufferSize);
    DBG_SEP(); DBG_ARG_HEX("ResultSize", ResultSize);
    DBG_END_ARGS();
    (void)ImagePathName; (void)OptionName; (void)Type;
    (void)Buffer; (void)BufferSize;
    if (ResultSize) *ResultSize = 0;
    return STATUS_OBJECT_NAME_NOT_FOUND;
}

/* LdrQueryProcessModuleInformation — return module list info */
NTSTATUS __attribute__((stdcall)) LdrQueryProcessModuleInformation(
    PVOID SystemInformation, ULONG Size, ULONG *ReturnedSize)
{
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrQueryProcessModuleInformation");
    DBG_ARG_HEX("SystemInformation", SystemInformation);
    DBG_SEP(); DBG_ARG_UINT("Size", Size);
    DBG_SEP(); DBG_ARG_HEX("ReturnedSize", ReturnedSize);
    DBG_END_ARGS();
    /* Return just the header with count=0 */
    if (ReturnedSize) *ReturnedSize = sizeof(ULONG);
    if (SystemInformation && Size >= sizeof(ULONG))
        *(ULONG *)SystemInformation = 0; /* NumberOfModules */
    return STATUS_SUCCESS;
}

void __attribute__((stdcall)) LdrShutdownProcess(void) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrShutdownProcess"); DBG_END_ARGS();
    /* No-op — process is shutting down */
}

/* LdrSystemDllInitBlock — data export */
unsigned char LdrSystemDllInitBlock[256] = {0};

/* =====================================================================
 * Rtl* functions — already correctly implemented, kept as-is
 * ===================================================================== */

void * __attribute__((stdcall)) RtlGetUnloadEventTrace(void) { return NULL; }
void __attribute__((stdcall)) RtlGetUnloadEventTraceEx(ULONG **ElementSize, ULONG **ElementCount, void **EventTrace) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlGetUnloadEventTraceEx");
    DBG_ARG_HEX("ElementSize", ElementSize);
    DBG_SEP(); DBG_ARG_HEX("ElementCount", ElementCount);
    DBG_SEP(); DBG_ARG_HEX("EventTrace", EventTrace);
    DBG_END_ARGS();
    static ULONG zero1 = 0, zero2 = 0;
    if (ElementSize) *ElementSize = &zero1;
    if (ElementCount) *ElementCount = &zero2;
    if (EventTrace) *EventTrace = NULL;
}

NTSTATUS __attribute__((stdcall)) RtlQueryRegistryValuesEx(
    ULONG RelativeTo, const WCHAR *Path, void *QueryTable, PVOID Context, PVOID Environment) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlQueryRegistryValuesEx");
    DBG_ARG_UINT("RelativeTo", RelativeTo);
    DBG_SEP(); DBG_ARG_WSTR("Path", Path);
    DBG_SEP(); DBG_ARG_HEX("QueryTable", QueryTable);
    DBG_SEP(); DBG_ARG_HEX("Context", Context);
    DBG_SEP(); DBG_ARG_HEX("Environment", Environment);
    DBG_END_ARGS();
    (void)RelativeTo; (void)Path; (void)QueryTable; (void)Context; (void)Environment;
    return STATUS_OBJECT_NAME_NOT_FOUND;
}

NTSTATUS __attribute__((stdcall)) RtlSetSearchPathMode(ULONG Flags) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlSetSearchPathMode"); DBG_ARG_UINT("Flags", Flags); DBG_END_ARGS();
    (void)Flags;
    return STATUS_SUCCESS;
}

/* Rtlx* forwarders */
extern ULONG __attribute__((stdcall)) RtlAnsiStringToUnicodeSize(const void *);
extern ULONG __attribute__((stdcall)) RtlOemStringToUnicodeSize(const void *);
extern ULONG __attribute__((stdcall)) RtlUnicodeStringToAnsiSize(const void *);
extern ULONG __attribute__((stdcall)) RtlUnicodeStringToOemSize(const void *);

ULONG __attribute__((stdcall)) RtlxAnsiStringToUnicodeSize(const void *str) { return RtlAnsiStringToUnicodeSize(str); }
ULONG __attribute__((stdcall)) RtlxOemStringToUnicodeSize(const void *str) { return RtlOemStringToUnicodeSize(str); }
ULONG __attribute__((stdcall)) RtlxUnicodeStringToAnsiSize(const void *str) { return RtlUnicodeStringToAnsiSize(str); }
ULONG __attribute__((stdcall)) RtlxUnicodeStringToOemSize(const void *str) { return RtlUnicodeStringToOemSize(str); }

/* RtlLargeInteger arithmetic */
LONGLONG __attribute__((stdcall)) RtlConvertLongToLargeInteger(LONG l) { return (LONGLONG)l; }
LONGLONG __attribute__((stdcall)) RtlConvertUlongToLargeInteger(ULONG l) { return (LONGLONG)(unsigned long long)l; }
LONGLONG __attribute__((stdcall)) RtlEnlargedIntegerMultiply(LONG a, LONG b) { return (LONGLONG)a * b; }
ULONG __attribute__((stdcall)) RtlEnlargedUnsignedDivide(unsigned long long a, ULONG b, ULONG *rem) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlEnlargedUnsignedDivide");
    DBG_ARG_HEX("a", a);
    DBG_SEP(); DBG_ARG_UINT("b", b);
    DBG_SEP(); DBG_ARG_HEX("rem", rem);
    DBG_END_ARGS();
    if (rem) *rem = (ULONG)(a % b);
    return (ULONG)(a / b);
}
unsigned long long __attribute__((stdcall)) RtlEnlargedUnsignedMultiply(ULONG a, ULONG b) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlEnlargedUnsignedMultiply"); DBG_ARG_UINT("a", a); DBG_SEP(); DBG_ARG_UINT("b", b); DBG_END_ARGS();
    return (unsigned long long)a * b;
}
LONGLONG __attribute__((stdcall)) RtlExtendedIntegerMultiply(LONGLONG a, LONG b) { return a * b; }
LONGLONG __attribute__((stdcall)) RtlExtendedLargeIntegerDivide(LONGLONG a, ULONG b, ULONG *rem) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlExtendedLargeIntegerDivide");
    DBG_ARG_INT("a", a);
    DBG_SEP(); DBG_ARG_UINT("b", b);
    DBG_SEP(); DBG_ARG_HEX("rem", rem);
    DBG_END_ARGS();
    if (rem) *rem = (ULONG)(a % b);
    return a / b;
}
LONGLONG __attribute__((stdcall)) RtlExtendedMagicDivide(LONGLONG a, LONGLONG b, LONG shift) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlExtendedMagicDivide");
    DBG_ARG_INT("a", a);
    DBG_SEP(); DBG_ARG_INT("b", b);
    DBG_SEP(); DBG_ARG_INT("shift", shift);
    DBG_END_ARGS();
    /* Magic division: (a * b) >> (64 + shift) */
    /* Use 128-bit multiply via __int128 */
    __int128 result = (__int128)a * b;
    return (LONGLONG)(result >> (64 + shift));
}
LONGLONG __attribute__((stdcall)) RtlLargeIntegerAdd(LONGLONG a, LONGLONG b) { return a + b; }
LONGLONG __attribute__((stdcall)) RtlLargeIntegerArithmeticShift(LONGLONG a, LONG shift) { return a >> shift; }
LONGLONG __attribute__((stdcall)) RtlLargeIntegerDivide(LONGLONG a, LONGLONG b, LONGLONG *rem) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlLargeIntegerDivide");
    DBG_ARG_INT("a", a);
    DBG_SEP(); DBG_ARG_INT("b", b);
    DBG_SEP(); DBG_ARG_HEX("rem", rem);
    DBG_END_ARGS();
    if (rem) *rem = a % b;
    return a / b;
}
LONGLONG __attribute__((stdcall)) RtlLargeIntegerNegate(LONGLONG a) { return -a; }
LONGLONG __attribute__((stdcall)) RtlLargeIntegerShiftLeft(LONGLONG a, LONG shift) { return a << shift; }
LONGLONG __attribute__((stdcall)) RtlLargeIntegerShiftRight(LONGLONG a, LONG shift) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlLargeIntegerShiftRight"); DBG_ARG_INT("a", a); DBG_SEP(); DBG_ARG_INT("shift", shift); DBG_END_ARGS();
    return (LONGLONG)((unsigned long long)a >> shift);
}
LONGLONG __attribute__((stdcall)) RtlLargeIntegerSubtract(LONGLONG a, LONGLONG b) { return a - b; }

/* Growable function table — SEH for JIT code */
typedef struct _RTL_LIST_ENTRY_MIN {
    struct _RTL_LIST_ENTRY_MIN *Flink;
    struct _RTL_LIST_ENTRY_MIN *Blink;
} RTL_LIST_ENTRY_MIN;

void * __attribute__((stdcall)) RtlGetFunctionTableListHead(void)
{
    static RTL_LIST_ENTRY_MIN head = { &head, &head };

    return &head;
}

/* RtlAddGrowableFunctionTable, RtlGrowFunctionTable, RtlDeleteGrowableFunctionTable and
 * RtlInstallFunctionTableCallback: real on x86-64 (ntdll_myos_signal.c); the stubs stay for the
 * ARM builds, whose signal files do not have them */
#if !defined(__x86_64__) || defined(__arm64ec__) || defined(__aarch64__)
NTSTATUS __attribute__((stdcall)) RtlAddGrowableFunctionTable(
    void **DynamicTable, void *FunctionTable, ULONG EntryCount,
    ULONG MaximumEntryCount, ULONG_PTR RangeBase, ULONG_PTR RangeEnd) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlAddGrowableFunctionTable");
    DBG_ARG_HEX("DynamicTable", DynamicTable);
    DBG_SEP(); DBG_ARG_HEX("FunctionTable", FunctionTable);
    DBG_SEP(); DBG_ARG_UINT("EntryCount", EntryCount);
    DBG_SEP(); DBG_ARG_UINT("MaximumEntryCount", MaximumEntryCount);
    DBG_SEP(); DBG_ARG_UINT("RangeBase", RangeBase);
    DBG_SEP(); DBG_ARG_UINT("RangeEnd", RangeEnd);
    DBG_END_ARGS();
    (void)FunctionTable; (void)EntryCount; (void)MaximumEntryCount;
    (void)RangeBase; (void)RangeEnd;
    if (DynamicTable) *DynamicTable = (void *)1; /* non-NULL dummy */
    return STATUS_SUCCESS;
}

void __attribute__((stdcall)) RtlDeleteGrowableFunctionTable(void *DynamicTable) { (void)DynamicTable; }
void __attribute__((stdcall)) RtlGrowFunctionTable(void *DynamicTable, ULONG NewEntryCount) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlGrowFunctionTable"); DBG_ARG_HEX("DynamicTable", DynamicTable); DBG_SEP(); DBG_ARG_UINT("NewEntryCount", NewEntryCount); DBG_END_ARGS();
    (void)DynamicTable; (void)NewEntryCount;
}

BOOLEAN __attribute__((stdcall)) RtlInstallFunctionTableCallback(
    ULONG_PTR TableIdentifier, ULONG_PTR BaseAddress, ULONG Length,
    void *Callback, PVOID Context, const WCHAR *OutOfProcessCallbackDll) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlInstallFunctionTableCallback");
    DBG_ARG_UINT("TableIdentifier", TableIdentifier);
    DBG_SEP(); DBG_ARG_UINT("BaseAddress", BaseAddress);
    DBG_SEP(); DBG_ARG_UINT("Length", Length);
    DBG_SEP(); DBG_ARG_HEX("Callback", Callback);
    DBG_SEP(); DBG_ARG_HEX("Context", Context);
    DBG_SEP(); DBG_ARG_WSTR("OutOfProcessCallbackDll", OutOfProcessCallbackDll);
    DBG_END_ARGS();
    (void)TableIdentifier; (void)BaseAddress; (void)Length;
    (void)Callback; (void)Context; (void)OutOfProcessCallbackDll;
    return TRUE;
}

#endif

void * __attribute__((stdcall)) RtlLookupFunctionTable(
    ULONG_PTR ControlPc, ULONG_PTR *ImageBase, ULONG *Length) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlLookupFunctionTable");
    DBG_ARG_UINT("ControlPc", ControlPc);
    DBG_SEP(); DBG_ARG_HEX("ImageBase", ImageBase);
    DBG_SEP(); DBG_ARG_HEX("Length", Length);
    DBG_END_ARGS();
    (void)ControlPc;
    if (ImageBase) *ImageBase = 0;
    if (Length) *Length = 0;
    return NULL;
}

/* =====================================================================
 * CRT / math functions
 * ===================================================================== */

/* Written out here: the compiler's __builtin_sin is a call of sin - of this very function, without end.
 * Series on a small range around zero (the rest of the argument goes into a table, a quarter turn or a power of two); good to one to three units in the last
 * place, angles up to 2^90. */
static unsigned long long f64_bits(double x) { union { double d; unsigned long long u; } v; v.d = x; return v.u; }
static double f64_make(unsigned long long u) { union { double d; unsigned long long u; } v; v.u = u; return v.d; }
#define F64_NAN f64_make(0x7ff8000000000000ull)
#define F64_INF f64_make(0x7ff0000000000000ull)
static int f64_odd(double y) {                       /* 0 = no whole number, 1 = odd, 2 = even */
    double a = __builtin_fabs(y);
    if (!(a < 9007199254740992.0)) return a == a ? 2 : 0;
    if ((double)(long long)a != a) return 0;
    return (long long)a & 1 ? 1 : 2;
}
/* x without its quarter turns: hi + lo between -pi/4 and pi/4; answers the number of quarters (0..3) */
static int quarter_turns(double x, double *hi, double *lo) {
    static const double p[4] = { 0x1.921fb544p+0, 0x1.0b4611a6p-34, 0x1.3198a2ep-69, 0x1.b839a252049c1p-104 };     /* pi / 2 in pieces of 33 bits */
    double h = x, l = 0;
    int q = 0;
    while (__builtin_fabs(h) > 0.7853981633974483) {
        double k = h * 0.6366197723675814;
        if (__builtin_fabs(k) >= 1048576.0) k = f64_make(f64_bits(k) & 0xffffffff00000000ull);               /* the first 20 bits: every product below is exact */
        else k = (double)(long long)(k + (k < 0 ? -0.5 : 0.5));
        for (int i = 0; i < 4; i++) { double b = -k * p[i], s = h + b, z = s - h; l += (h - (s - z)) + (b - z); h = s; }
        { double s = h + l; l -= s - h; h = s; }
        if (__builtin_fabs(k) < 9007199254740992.0) q += (int)((long long)k & 3);
    }
    *hi = h; *lo = l;
    return q & 3;
}
static double sin_small(double x, double l) {
    double z = x * x;
    return x + (x * z * (-1.0 / 6 + z * (1.0 / 120 + z * (-1.0 / 5040 + z * (1.0 / 362880 + z * (-1.0 / 39916800 + z * (1.0 / 6227020800.0 + z * (-1.0 / 1307674368000.0))))))) + l * (1 - z / 2));
}
static double cos_small(double x, double l) {
    double z = x * x, h = z / 2, w = 1 - h;
    return w + (((1 - w) - h) + (z * z * (1.0 / 24 + z * (-1.0 / 720 + z * (1.0 / 40320 + z * (-1.0 / 3628800 + z * (1.0 / 479001600 + z * (-1.0 / 87178291200.0 + z * (1.0 / 20922789888000.0))))))) - x * l));
}
double __attribute__((cdecl)) sin(double x) {
    double h, l;
    if (__builtin_fabs(x) < 1e-9 || x != x) return x;
    if (__builtin_fabs(x) == F64_INF) return F64_NAN;
    switch (quarter_turns(x, &h, &l)) { case 0: return sin_small(h, l); case 1: return cos_small(h, l); case 2: return -sin_small(h, l); default: return -cos_small(h, l); }
}
double __attribute__((cdecl)) cos(double x) {
    double h, l;
    if (x != x) return x;
    if (__builtin_fabs(x) == F64_INF) return F64_NAN;
    switch (quarter_turns(x, &h, &l)) { case 0: return cos_small(h, l); case 1: return -sin_small(h, l); case 2: return -cos_small(h, l); default: return sin_small(h, l); }
}
double __attribute__((cdecl)) tan(double x) {
    double h, l, s, c;
    if (__builtin_fabs(x) < 1e-9 || x != x) return x;
    if (__builtin_fabs(x) == F64_INF) return F64_NAN;
    if (quarter_turns(x, &h, &l) & 1) { s = -cos_small(h, l); c = sin_small(h, l); } else { s = sin_small(h, l); c = cos_small(h, l); }
    return s / c;
}
double __attribute__((cdecl)) atan(double x) {
    static const double at[9] = { 0, 0.12435499454676144, 0.24497866312686414, 0.3587706702705722, 0.4636476090008061, 0.5585993153435624, 0.6435011087932844, 0.7188299996216245, 0.7853981633974483 };
    double a = __builtin_fabs(x), t, z, r;
    int k, over = a > 1;
    if (x != x || a < 1e-9) return x;
    if (over) a = 1 / a;
    k = (int)(a * 8 + 0.5);
    t = (a - k * 0.125) / (1 + a * k * 0.125); z = t * t;
    r = at[k] + (t + t * z * (-1.0 / 3 + z * (1.0 / 5 + z * (-1.0 / 7 + z * (1.0 / 9 + z * (-1.0 / 11 + z * (1.0 / 13)))))));
    if (over) r = 1.5707963267948966 - (r - 6.123233995736766e-17);
    return x < 0 ? -r : r;
}
double __attribute__((cdecl)) atan2(double y, double x) {
    int left = (long long)f64_bits(x) < 0, down = (long long)f64_bits(y) < 0;
    double ay = __builtin_fabs(y), ax = __builtin_fabs(x), r;
    if (x != x || y != y) return F64_NAN;
    if (ay == 0) r = left ? 3.141592653589793 : 0;
    else if (ax == 0) r = 1.5707963267948966;
    else if (ax == F64_INF) r = ay == F64_INF ? (left ? 2.356194490192345 : 0.7853981633974483) : left ? 3.141592653589793 : 0;
    else if (ay == F64_INF) r = 1.5707963267948966;
    else { r = atan(ay / ax); if (left) r = 3.141592653589793 - (r - 1.2246467991473532e-16); }
    return down ? -r : r;
}
/* log(x) = hi + lo, x > 0 and finite */
static void log_parts(double x, double *hi, double *lo) {
    static const double ln2_hi = 0x1.62e42feep-1, ln2_lo = 0x1.a39ef35793c76p-33;
    unsigned long long u;
    int k = 0;
    double f, s, z, r, a, b, c, t;
    if (x < 2.2250738585072014e-308) { x *= 18014398509481984.0; k = -54; }
    u = f64_bits(x); k += (int)(u >> 52) - 1023; x = f64_make((u & 0xfffffffffffffull) | 0x3ff0000000000000ull);
    if (x > 1.4142135623730951) { x *= 0.5; k++; }
    f = x - 1; s = f / (2 + f); z = s * s;
    r = z * (2.0 / 3 + z * (2.0 / 5 + z * (2.0 / 7 + z * (2.0 / 9 + z * (2.0 / 11 + z * (2.0 / 13 + z * (2.0 / 15 + z * (2.0 / 17 + z * (2.0 / 19 + z * (2.0 / 21))))))))));
    a = k * ln2_hi; b = f; c = k * ln2_lo - s * (f - r);
    t = a + b; b = k ? b - (t - a) : 0;                   /* (a is the larger one as soon as there is a power of two) */
    *hi = t + (b + c); *lo = (t - *hi) + (b + c);
}
double __attribute__((cdecl)) log(double x) {
    double h, l;
    if (x != x || x == F64_INF) return x;
    if (x == 0) return -F64_INF;
    if (x < 0) return F64_NAN;
    log_parts(x, &h, &l);
    return h;
}
static double exp_parts(double h, double l) {
    double k, r, p, two;
    int n;
    if (h > 709.79) return F64_INF;
    if (h < -745.2) return 0;
    k = (double)(int)(h * 1.4426950408889634 + (h < 0 ? -0.5 : 0.5)); n = (int)k;
    r = (h - k * 0x1.62e42feep-1) - (k * 0x1.a39ef35793c76p-33 - l);
    p = 1.0 / 479001600; p = p * r + 1.0 / 39916800; p = p * r + 1.0 / 3628800; p = p * r + 1.0 / 362880; p = p * r + 1.0 / 40320; p = p * r + 1.0 / 5040; p = p * r + 1.0 / 720; p = p * r + 1.0 / 120;
    p = p * r + 1.0 / 24; p = p * r + 1.0 / 6; p = p * r + 0.5; p = 1 + (r + r * r * p);
    if (n > 1023) { p *= 2; n--; }
    two = 1; if (n < -1022) { two = 0x1p-60; n += 60; }                /* (results below the smallest normal number are rounded once, at the end) */
    return p * f64_make((unsigned long long)(n + 1023) << 52) * two;
}
static double product_rest(double a, double b, double p) {     /* a * b - p without rounding, p = a * b rounded */
    double c = 134217729.0, t = a * c, ah = t - (t - a), al = a - ah, bh, bl;
    t = b * c; bh = t - (t - b); bl = b - bh;
    return ((ah * bh - p) + ah * bl + al * bh) + al * bl;
}
double __attribute__((cdecl)) pow(double x, double y) {
    double ax = __builtin_fabs(x), ay = __builtin_fabs(y), h, l, r, sign = 1;
    int whole = f64_odd(y);
    if (y == 0 || x == 1) return 1;
    if (x != x || y != y) return F64_NAN;
    if (ay == F64_INF) return ax == 1 ? 1 : (ax > 1) == (y > 0) ? F64_INF : 0;
    if ((long long)f64_bits(x) < 0 && whole == 1) sign = -1;
    if (ax == 0 || ax == F64_INF) return sign * ((ax == 0) == (y > 0) ? 0 : F64_INF);
    if (x < 0 && !whole) return F64_NAN;
    if (ax == 1) return sign;
    if (whole && ay <= 1024) {                            /* whole powers by multiplying, with the rest of every product: pow(10, 3) has to be 1000 */
        double b = ax, bl = 0, rl = 0, e;
        int n = (int)ay;
        for (r = 1; n && b < 1e150 && b > 1e-150 && r < 1e150 && r > 1e-150;) {
            if (n & 1) { double t = r * b; e = product_rest(r, b, t) + r * bl + rl * b; r = t + e; rl = e - (r - t); }
            if (n >>= 1) { double t = b * b; e = product_rest(b, b, t) + 2 * b * bl; b = t + e; bl = e - (b - t); }
        }
        if (!n && y > 0) return sign * r;
        if (!n && r < 1e150 && r > 1e-150) { double t = 1 / r; e = t * r; return sign * (t + t * (((1 - e) - product_rest(t, r, e)) - t * rl)); }
    }
    log_parts(ax, &h, &l);
    if (ay > 1e19) return sign * ((h > 0) == (y > 0) ? F64_INF : 0);
    r = y * h;
    return sign * exp_parts(r, product_rest(y, h, r) + y * l);
}
double __attribute__((cdecl)) sqrt(double x) { return __builtin_sqrt(x); }
double __attribute__((cdecl)) ceil(double x) { return __builtin_ceil(x); }
double __attribute__((cdecl)) floor(double x) { return __builtin_floor(x); }
double __attribute__((cdecl)) fabs(double x) { return __builtin_fabs(x); }
int    __attribute__((cdecl)) abs(int x) { return x < 0 ? -x : x; }
long   __attribute__((cdecl)) labs(long x) { return x < 0 ? -x : x; }

extern int _vsnprintf(char *, unsigned long long, const char *, __builtin_va_list);
int __attribute__((cdecl)) _snprintf(char *buf, unsigned long long size, const char *fmt, ...) {
    __builtin_va_list args;
    __builtin_va_start(args, fmt);
    int ret = _vsnprintf(buf, size, fmt, args);
    __builtin_va_end(args);
    return ret;
}

int __attribute__((cdecl)) _strcmpi(const char *a, const char *b) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "_strcmpi"); DBG_ARG_STR("a", a); DBG_SEP(); DBG_ARG_STR("b", b); DBG_END_ARGS();
    while (*a && *b) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return ca - cb;
        a++; b++;
    }
    char ca = *a, cb = *b;
    if (ca >= 'A' && ca <= 'Z') ca += 32;
    if (cb >= 'A' && cb <= 'Z') cb += 32;
    return ca - cb;
}

/* i386-only CRT functions */
double __attribute__((cdecl)) _CIcos(void) { return 1.0; }
double __attribute__((cdecl)) _CIsin(void) { return 0.0; }
double __attribute__((cdecl)) _CIlog(void) { return 0.0; }
double __attribute__((cdecl)) _CIpow(void) { return 1.0; }
double __attribute__((cdecl)) _CIsqrt(void) { return 0.0; }

/* i386 integer math */
long long __attribute__((cdecl)) _alldiv(long long a, long long b) { return b ? a / b : 0; }
long long __attribute__((cdecl)) _allmul(long long a, long long b) { return a * b; }
long long __attribute__((cdecl)) _allrem(long long a, long long b) { return b ? a % b : 0; }
long long __attribute__((cdecl)) _allshl(long long a, long shift) { return a << shift; }
long long __attribute__((cdecl)) _allshr(long long a, long shift) { return a >> shift; }
unsigned long long __attribute__((cdecl)) _aulldiv(unsigned long long a, unsigned long long b) { return b ? a / b : 0; }
unsigned long long __attribute__((cdecl)) _aullrem(unsigned long long a, unsigned long long b) { return b ? a % b : 0; }
unsigned long long __attribute__((cdecl)) _aullshr(unsigned long long a, long shift) { return a >> shift; }
long long __attribute__((cdecl)) _alldvrm(long long a, long long b) { return b ? a / b : 0; }
unsigned long long __attribute__((cdecl)) _aulldvrm(unsigned long long a, unsigned long long b) { return b ? a / b : 0; }

void __attribute__((cdecl)) _alloca_probe(void) {}
void __attribute__((cdecl)) _chkstk(void) {}

long __attribute__((cdecl)) _ftol(void) { return 0; }
long __attribute__((cdecl)) _ftol2(void) { return 0; }
long __attribute__((cdecl)) _ftol2_sse(void) { return 0; }

void __attribute__((stdcall)) _local_unwind(void *frame, void *target) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "_local_unwind"); DBG_ARG_HEX("frame", frame); DBG_SEP(); DBG_ARG_HEX("target", target); DBG_END_ARGS();
    (void)frame; (void)target;
}

/* =====================================================================
 * Misc / Wine-internal / ARM64EC
 * ===================================================================== */

#ifndef MYOS_ARM64EC   /* an ARM64EC ntdll has the real one (signal_arm64ec.c) */
void __attribute__((stdcall)) KiUserEmulationDispatcher(void *context) { (void)context; }
#endif
void __attribute__((stdcall)) ProcessPendingCrossProcessEmulatorWork(void) {}
void __attribute__((cdecl)) __chkstk_arm64ec(void) {}
void __attribute__((cdecl)) __jump_unwind(void *frame, void *target) { (void)frame; (void)target; }

/* _setjmpex / longjmp — forward to Wine assembly implementations */
#if defined(MYOS_ARM64EC)
/* ARM64EC: NTDLL__setjmpex / NTDLL_longjmp of signal_arm64ec.c are exported under these names
 * through the .def file (wine/Makefile) */
#elif defined(__aarch64__)
/* Wine's NTDLL__setjmpex(buf, frame) saves the CALLER's sp/lr, so these must be real tail
 * jumps with Frame = 0 (a C wrapper would record its own, already-returned frame). */
__asm__(".text\n"
        ".globl _setjmp\n_setjmp:\n\tmov x1, #0\n\tb NTDLL__setjmpex\n"
        ".globl _setjmpex\n_setjmpex:\n\tb NTDLL__setjmpex\n"
        ".globl longjmp\nlongjmp:\n\tb NTDLL_longjmp\n");
#else
/* Tail jumps with Frame = 0 here too.  As a C function _setjmp handed on whatever rdx held, and a fault inside a __TRY block
 * of ntdll or win32u was then "unwound" to a frame at 0x6e instead of being caught: "err: invalid end frame", 0xC0000029,
 * the program gone (Steam and Acrobat at their end; 2026-12-23). */
__asm__(".text\n"
        ".globl _setjmp\n_setjmp:\n\txorl %edx, %edx\n\tjmp NTDLL__setjmpex\n"
        ".globl _setjmpex\n_setjmpex:\n\tjmp NTDLL__setjmpex\n"
        ".globl longjmp\nlongjmp:\n\tjmp NTDLL_longjmp\n");
#endif

/* _fltused — linker marker for floating-point usage */
int _fltused = 0x9875;

/* =====================================================================
 * Ldr* stubs (missing from Wine 11.6 comparison)
 * ===================================================================== */
NTSTATUS __attribute__((stdcall)) LdrEnumResources(void *mod, void *type, void *name, void *lang, void *res, ULONG *count) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrEnumResources");
    DBG_ARG_HEX("mod", mod);
    DBG_SEP(); DBG_ARG_HEX("type", type);
    DBG_SEP(); DBG_ARG_HEX("name", name);
    DBG_SEP(); DBG_ARG_HEX("lang", lang);
    DBG_SEP(); DBG_ARG_HEX("res", res);
    DBG_SEP(); DBG_ARG_HEX("count", count);
    DBG_END_ARGS();
    (void)mod; (void)type; (void)name; (void)lang; (void)res;
    if (count) *count = 0;
    return STATUS_SUCCESS;
}
NTSTATUS __attribute__((stdcall)) LdrFlushAlternateResourceModules(void) { return STATUS_SUCCESS; }
NTSTATUS __attribute__((stdcall)) LdrInitShimEngineDynamic(void *mod) { (void)mod; return STATUS_SUCCESS; }
NTSTATUS __attribute__((stdcall)) LdrLoadAlternateResourceModule(void *mod, void *buf) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrLoadAlternateResourceModule");
    DBG_ARG_HEX("mod", mod);
    DBG_SEP(); DBG_ARG_HEX("buf", buf);
    DBG_END_ARGS();
    (void)mod;
    /* Keep callers on the no-MUI-resource path. */
    if (buf) ((WCHAR *)buf)[0] = 0;
    return STATUS_SUCCESS;
}
void     __attribute__((stdcall)) LdrSetAppCompatDllRedirectionCallback(void *cb1, void *cb2) { (void)cb1; (void)cb2; }
void     __attribute__((stdcall)) LdrSetDllManifestProber(void *cb) { (void)cb; }
NTSTATUS __attribute__((stdcall)) LdrUnloadAlternateResourceModule(void *mod) { (void)mod; return STATUS_SUCCESS; }
NTSTATUS __attribute__((stdcall)) LdrVerifyImageMatchesChecksum(HANDLE file, void *cb, void *ctx, void *out) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "LdrVerifyImageMatchesChecksum");
    DBG_ARG_HEX("file", file);
    DBG_SEP(); DBG_ARG_HEX("cb", cb);
    DBG_SEP(); DBG_ARG_HEX("ctx", ctx);
    DBG_SEP(); DBG_ARG_HEX("out", out);
    DBG_END_ARGS();
    (void)file; (void)cb; (void)ctx; (void)out; return STATUS_SUCCESS;
}

/* =====================================================================
 * Pfx* (prefix table — never used in Wine DLLs, stub only)
 * ===================================================================== */
void * __attribute__((stdcall)) PfxFindPrefix(void *table, void *str) { (void)table; (void)str; return NULL; }
void   __attribute__((stdcall)) PfxInitialize(void *table) { (void)table; }
BOOLEAN __attribute__((stdcall)) PfxInsertPrefix(void *table, void *str, void *elem) { (void)table; (void)str; (void)elem; return 0; }
void   __attribute__((stdcall)) PfxRemovePrefix(void *table, void *elem) { (void)table; (void)elem; }

/* =====================================================================
 * Rtl* stubs (missing from Wine 11.6 comparison)
 * ===================================================================== */
typedef struct _GUID_S {
    ULONG Data1;
    USHORT Data2;
    USHORT Data3;
    unsigned char Data4[8];
} GUID_S;

typedef struct _MYOS_RXACT_DATA {
    ULONG ActionCount;
    ULONG BufferSize;
    ULONG CurrentSize;
} MYOS_RXACT_DATA;

typedef struct _MYOS_RXACT_CONTEXT {
    HANDLE RootDirectory;
    HANDLE KeyHandle;
    BOOLEAN CanUseHandles;
    MYOS_RXACT_DATA *Data;
} MYOS_RXACT_CONTEXT;

typedef struct _MYOS_PROPERTY_ENTRY {
    ULONG Id;
    WCHAR Name[64];
} MYOS_PROPERTY_ENTRY;

typedef struct _MYOS_PROPERTY_SET {
    GUID_S ClassId;
    ULONG EntryCount;
    MYOS_PROPERTY_ENTRY Entries[16];
} MYOS_PROPERTY_SET;

typedef struct _MYOS_DEBUG_BUFFER {
    HANDLE SectionHandle;
    void *SectionBase;
    void *RemoteSectionBase;
    ULONG SectionBaseDelta;
    HANDLE EventPairHandle;
    ULONG_PTR Unknown[2];
    HANDLE RemoteThreadHandle;
    ULONG InfoClassMask;
    ULONG_PTR SizeOfInfo;
    ULONG_PTR AllocatedSize;
    ULONG SectionSize;
    void *ModuleInformation;
    void *BackTraceInformation;
    void *HeapInformation;
    void *LockInformation;
    void *Reserved[8];
} MYOS_DEBUG_BUFFER;

typedef struct _MYOS_DEBUG_LOCK_INFORMATION {
    void *Address;
    USHORT Type;
    USHORT CreatorBackTraceIndex;
    ULONG OwnerThreadId;
    ULONG ActiveCount;
    ULONG ContentionCount;
    ULONG EntryCount;
    ULONG RecursionCount;
    ULONG NumberOfSharedWaiters;
    ULONG NumberOfExclusiveWaiters;
} MYOS_DEBUG_LOCK_INFORMATION;

typedef struct _MYOS_RTL_MEMORY_STREAM {
    void *Vtbl;
    LONG RefCount;
    void (__attribute__((stdcall)) *FinalRelease)(void *);
    unsigned char *Start;
    unsigned char *Current;
    unsigned char *End;
    HANDLE ProcessHandle;
} MYOS_RTL_MEMORY_STREAM;

NTSTATUS __attribute__((stdcall)) RtlAddAttributeActionToRXact(void *rxact, ULONG op,
    UNICODE_STRING_S *key, UNICODE_STRING_S *attr, ULONG type, void *data, ULONG len);
NTSTATUS __attribute__((stdcall)) RtlApplyRXactNoFlush(void *rxact);
NTSTATUS __attribute__((stdcall)) RtlSetPropertySetClassId(void *set, GUID_S *clsid);

static size_t myos_local_wcslen(const WCHAR *s)
{
    size_t len = 0;
    if (!s) return 0;
    while (s[len]) len++;
    return len;
}

static WCHAR myos_upcase_wchar(WCHAR ch)
{
    if (ch >= 'a' && ch <= 'z') return ch - ('a' - 'A');
    return ch;
}

static int myos_is_shortname_direct_char(WCHAR ch, BOOLEAN allow_extended)
{
    ch = myos_upcase_wchar(ch);
    if ((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')) return 1;
    switch (ch)
    {
    case '$':
    case '%':
    case '\'':
    case '-':
    case '_':
    case '@':
    case '~':
    case '`':
    case '!':
    case '(':
    case ')':
    case '{':
    case '}':
    case '^':
    case '#':
    case '&':
        return 1;
    default:
        break;
    }
    return allow_extended && ch >= 0x80;
}

static WCHAR myos_shortname_sanitize_char(WCHAR ch, BOOLEAN allow_extended)
{
    ch = myos_upcase_wchar(ch);
    if (myos_is_shortname_direct_char(ch, allow_extended)) return ch;
    switch (ch)
    {
    case ':':
    case ';':
    case ',':
    case '+':
    case '=':
    case '[':
    case ']':
        return '_';
    default:
        return 0;
    }
}

static ULONG myos_generate_name_next_sequence(void *ctx)
{
    ULONG *state = (ULONG *)ctx;
    ULONG seq;

    if (!state) return 0;
    seq = *state;
    seq = seq ? (seq + 1) : 1;
    *state = seq;
    return seq;
}

static int myos_is_current_process_handle(HANDLE process)
{
    intptr_t value = (intptr_t)process;
    intptr_t pid = (intptr_t)myos_get_pid();

    return !process || value == -1 || value == pid;
}

static int myos_is_current_thread_handle(HANDLE thread)
{
    intptr_t value = (intptr_t)thread;
    int tid = myos_thread_self();

    if (tid <= 0) tid = (int)myos_get_pid();
    return !thread || value == -2 || value == (intptr_t)tid;
}

static void myos_invoke_remote_function(void *func, ULONG argc, void **args)
{
    typedef void (__attribute__((stdcall)) *call0_t)(void);
    typedef void (__attribute__((stdcall)) *call1_t)(ULONG_PTR);
    typedef void (__attribute__((stdcall)) *call2_t)(ULONG_PTR, ULONG_PTR);
    typedef void (__attribute__((stdcall)) *call3_t)(ULONG_PTR, ULONG_PTR, ULONG_PTR);
    typedef void (__attribute__((stdcall)) *call4_t)(ULONG_PTR, ULONG_PTR, ULONG_PTR, ULONG_PTR);
    ULONG_PTR arg0 = (args && argc > 0) ? (ULONG_PTR)args[0] : 0;
    ULONG_PTR arg1 = (args && argc > 1) ? (ULONG_PTR)args[1] : 0;
    ULONG_PTR arg2 = (args && argc > 2) ? (ULONG_PTR)args[2] : 0;
    ULONG_PTR arg3 = (args && argc > 3) ? (ULONG_PTR)args[3] : 0;

    switch (argc)
    {
    case 0:
        ((call0_t)func)();
        break;
    case 1:
        ((call1_t)func)(arg0);
        break;
    case 2:
        ((call2_t)func)(arg0, arg1);
        break;
    case 3:
        ((call3_t)func)(arg0, arg1, arg2);
        break;
    default:
        ((call4_t)func)(arg0, arg1, arg2, arg3);
        break;
    }
}

static HANDLE myos_process_heap_handle(void)
{
    PEB_MIN *peb = RtlGetCurrentPeb();
    return peb ? peb->ProcessHeap : NULL;
}

static void myos_list_initialize(LIST_ENTRY_S *head)
{
    if (!head) return;
    head->Flink = head;
    head->Blink = head;
}

static int myos_list_is_empty(const LIST_ENTRY_S *head)
{
    return !head || head->Flink == head;
}

static void myos_remove_entry_list(LIST_ENTRY_S *entry)
{
    LIST_ENTRY_S *prev;
    LIST_ENTRY_S *next;

    if (!entry) return;
    prev = entry->Blink;
    next = entry->Flink;
    if (prev) prev->Flink = next;
    if (next) next->Blink = prev;
}

static RTL_RANGE_ENTRY_MIN *myos_rtl_range_entry_from_link(LIST_ENTRY_S *entry)
{
    if (!entry) return NULL;
    return (RTL_RANGE_ENTRY_MIN *)((char *)entry - offsetof(RTL_RANGE_ENTRY_MIN, Entry));
}

static void myos_rangelist_ensure_initialized(RTL_RANGE_LIST_MIN *list)
{
    if (!list) return;
    if (!list->ListHead.Flink || !list->ListHead.Blink)
        myos_list_initialize(&list->ListHead);
}

static ULONG_PTR myos_align_down_ulong_ptr(ULONG_PTR value, ULONG alignment)
{
    if (!alignment) return value;
    return value - (value % alignment);
}

static void myos_rangelist_release_entry(RTL_RANGE_ENTRY_MIN *entry)
{
    HANDLE heap = myos_process_heap_handle();

    if (!entry || !heap) return;
    RtlFreeHeap(heap, 0, entry);
}

static int myos_guid_equal(const GUID_S *a, const GUID_S *b)
{
    if (!a || !b) return 0;
    if (a->Data1 != b->Data1 || a->Data2 != b->Data2 || a->Data3 != b->Data3) return 0;
    for (int i = 0; i < 8; ++i) if (a->Data4[i] != b->Data4[i]) return 0;
    return 1;
}

static WCHAR myos_guid_hex_digit(unsigned int value)
{
    static const WCHAR hex[] = {
        '0','1','2','3','4','5','6','7','8','9','A','B','C','D','E','F'
    };
    return hex[value & 0x0f];
}

static int myos_guid_parse_digit(WCHAR ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

static void myos_guid_to_string(const GUID_S *guid, WCHAR *name)
{
    int p = 0;
    unsigned char tail[8];

    if (!guid || !name) return;

    name[p++] = '{';
    for (int shift = 28; shift >= 0; shift -= 4) name[p++] = myos_guid_hex_digit((guid->Data1 >> shift) & 0x0f);
    name[p++] = '-';
    for (int shift = 12; shift >= 0; shift -= 4) name[p++] = myos_guid_hex_digit((guid->Data2 >> shift) & 0x0f);
    name[p++] = '-';
    for (int shift = 12; shift >= 0; shift -= 4) name[p++] = myos_guid_hex_digit((guid->Data3 >> shift) & 0x0f);
    name[p++] = '-';
    tail[0] = guid->Data4[0];
    tail[1] = guid->Data4[1];
    tail[2] = guid->Data4[2];
    tail[3] = guid->Data4[3];
    tail[4] = guid->Data4[4];
    tail[5] = guid->Data4[5];
    tail[6] = guid->Data4[6];
    tail[7] = guid->Data4[7];
    for (int i = 0; i < 2; ++i) {
        name[p++] = myos_guid_hex_digit(tail[i] >> 4);
        name[p++] = myos_guid_hex_digit(tail[i]);
    }
    name[p++] = '-';
    for (int i = 2; i < 8; ++i) {
        name[p++] = myos_guid_hex_digit(tail[i] >> 4);
        name[p++] = myos_guid_hex_digit(tail[i]);
    }
    name[p++] = '}';
    name[p] = 0;
}

static int myos_guid_from_string(const WCHAR *name, GUID_S *guid)
{
    WCHAR digits[32];
    int count = 0;

    if (!name || !guid) return 0;
    for (; *name; ++name) {
        if (*name == '{' || *name == '}' || *name == '-') continue;
        if (count >= 32) return 0;
        digits[count++] = *name;
    }
    if (count != 32) return 0;

    guid->Data1 = 0;
    for (int i = 0; i < 8; ++i) {
        int digit = myos_guid_parse_digit(digits[i]);
        if (digit < 0) return 0;
        guid->Data1 = (guid->Data1 << 4) | (ULONG)digit;
    }

    guid->Data2 = 0;
    for (int i = 8; i < 12; ++i) {
        int digit = myos_guid_parse_digit(digits[i]);
        if (digit < 0) return 0;
        guid->Data2 = (USHORT)((guid->Data2 << 4) | (USHORT)digit);
    }

    guid->Data3 = 0;
    for (int i = 12; i < 16; ++i) {
        int digit = myos_guid_parse_digit(digits[i]);
        if (digit < 0) return 0;
        guid->Data3 = (USHORT)((guid->Data3 << 4) | (USHORT)digit);
    }

    for (int i = 0; i < 8; ++i) {
        int hi = myos_guid_parse_digit(digits[16 + i * 2]);
        int lo = myos_guid_parse_digit(digits[17 + i * 2]);
        if (hi < 0 || lo < 0) return 0;
        guid->Data4[i] = (unsigned char)((hi << 4) | lo);
    }
    return 1;
}

static MYOS_PROPERTY_SET *myos_property_set_from_handle(void *set)
{
    return (MYOS_PROPERTY_SET *)set;
}

static MYOS_PROPERTY_ENTRY *myos_property_entry_for_id(MYOS_PROPERTY_SET *set, ULONG id, int create)
{
    ULONG index;

    if (!set) return NULL;
    for (index = 0; index < set->EntryCount; ++index) {
        if (set->Entries[index].Id == id) return &set->Entries[index];
    }
    if (!create || set->EntryCount >= (sizeof(set->Entries) / sizeof(set->Entries[0]))) return NULL;
    index = set->EntryCount++;
    memset(&set->Entries[index], 0, sizeof(set->Entries[index]));
    set->Entries[index].Id = id;
    return &set->Entries[index];
}

static NTSTATUS myos_rxact_require_started(MYOS_RXACT_CONTEXT *ctx)
{
    if (!ctx) return STATUS_INVALID_PARAMETER;
    if (!ctx->Data) return STATUS_RXACT_INVALID_STATE;
    return STATUS_SUCCESS;
}

static NTSTATUS myos_memory_stream_validate(MYOS_RTL_MEMORY_STREAM *stream)
{
    if (!stream) return STATUS_INVALID_PARAMETER;
    if (stream->RefCount <= 0) stream->RefCount = 1;
    if (!stream->Start) stream->Start = stream->Current;
    if (!stream->Current) stream->Current = stream->Start;
    if (!stream->End) stream->End = stream->Current;
    if (stream->Current < stream->Start || stream->End < stream->Current) return STATUS_INVALID_PARAMETER;
    return STATUS_SUCCESS;
}

NTSTATUS __attribute__((stdcall)) RtlAbortRXact(void *rxact)
{
    MYOS_RXACT_CONTEXT *ctx = (MYOS_RXACT_CONTEXT *)rxact;

    if (!ctx) return STATUS_INVALID_PARAMETER;
    if (!ctx->Data) return STATUS_RXACT_INVALID_STATE;
    myos_free(ctx->Data);
    ctx->Data = NULL;
    return STATUS_SUCCESS;
}
NTSTATUS __attribute__((stdcall)) RtlAddActionToRXact(void *rxact, ULONG op, UNICODE_STRING_S *key, ULONG type, void *data, ULONG len) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlAddActionToRXact");
    DBG_ARG_HEX("rxact", rxact);
    DBG_SEP(); DBG_ARG_UINT("op", op);
    DBG_SEP(); DBG_ARG_HEX("key", key);
    DBG_SEP(); DBG_ARG_UINT("type", type);
    DBG_SEP(); DBG_ARG_HEX("data", data);
    DBG_SEP(); DBG_ARG_UINT("len", len);
    DBG_END_ARGS();
    (void)key; (void)type; (void)data; (void)len;
    return RtlAddAttributeActionToRXact(rxact, op, key, NULL, type, data, len);
}
NTSTATUS __attribute__((stdcall)) RtlAddAttributeActionToRXact(void *rxact, ULONG op, UNICODE_STRING_S *key, UNICODE_STRING_S *attr, ULONG type, void *data, ULONG len) {
    MYOS_RXACT_CONTEXT *ctx = (MYOS_RXACT_CONTEXT *)rxact;
    NTSTATUS status;
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlAddAttributeActionToRXact");
    DBG_ARG_HEX("rxact", rxact);
    DBG_SEP(); DBG_ARG_UINT("op", op);
    DBG_SEP(); DBG_ARG_HEX("key", key);
    DBG_SEP(); DBG_ARG_HEX("attr", attr);
    DBG_SEP(); DBG_ARG_UINT("type", type);
    DBG_SEP(); DBG_ARG_HEX("data", data);
    DBG_SEP(); DBG_ARG_UINT("len", len);
    DBG_END_ARGS();
    (void)op; (void)key; (void)attr; (void)type; (void)data; (void)len;
    status = myos_rxact_require_started(ctx);
    if (status != STATUS_SUCCESS) return status;
    ctx->Data->ActionCount++;
    ctx->Data->CurrentSize += sizeof(ULONG);
    return STATUS_SUCCESS;
}
NTSTATUS __attribute__((stdcall)) RtlApplyRXact(void *rxact)
{
    return RtlApplyRXactNoFlush(rxact);
}

NTSTATUS __attribute__((stdcall)) RtlApplyRXactNoFlush(void *rxact)
{
    MYOS_RXACT_CONTEXT *ctx = (MYOS_RXACT_CONTEXT *)rxact;
    NTSTATUS status = myos_rxact_require_started(ctx);

    if (status != STATUS_SUCCESS) return status;
    myos_free(ctx->Data);
    ctx->Data = NULL;
    return STATUS_SUCCESS;
}

NTSTATUS __attribute__((stdcall)) RtlClosePropertySet(void *set)
{
    MYOS_PROPERTY_SET *prop_set = myos_property_set_from_handle(set);

    if (!prop_set) return STATUS_INVALID_PARAMETER;
    myos_free(prop_set);
    return STATUS_SUCCESS;
}
NTSTATUS __attribute__((stdcall)) RtlConsoleMultiByteToUnicodeN(WCHAR *dst, ULONG dstlen, ULONG *reslen, const char *src, ULONG srclen) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlConsoleMultiByteToUnicodeN");
    DBG_ARG_WSTR("dst", dst);
    DBG_SEP(); DBG_ARG_UINT("dstlen", dstlen);
    DBG_SEP(); DBG_ARG_HEX("reslen", reslen);
    DBG_SEP(); DBG_ARG_STR("src", src);
    DBG_SEP(); DBG_ARG_UINT("srclen", srclen);
    DBG_END_ARGS();
    /* Simple ASCII copy */
    ULONG i, max = dstlen / sizeof(WCHAR);
    if (srclen < max) max = srclen;
    for (i = 0; i < max; i++) dst[i] = (WCHAR)(unsigned char)src[i];
    if (reslen) *reslen = max * sizeof(WCHAR);
    return STATUS_SUCCESS;
}
NTSTATUS __attribute__((stdcall)) RtlConvertExclusiveToShared(void *rwl) { (void)rwl; return STATUS_SUCCESS; }
NTSTATUS __attribute__((stdcall)) RtlConvertSharedToExclusive(void *rwl) { (void)rwl; return STATUS_SUCCESS; }
NTSTATUS __attribute__((stdcall)) RtlConvertUiListToApiList(void *in, void *out, BOOLEAN flag) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlConvertUiListToApiList");
    DBG_ARG_HEX("in", in);
    DBG_SEP(); DBG_ARG_HEX("out", out);
    DBG_SEP(); DBG_ARG_UINT("flag", flag);
    DBG_END_ARGS();
    (void)in;
    (void)flag;
    if (!out) return STATUS_INVALID_PARAMETER;
    {
        UNICODE_STRING_S *api_list = (UNICODE_STRING_S *)out;
        api_list->Length = 0;
        if (api_list->Buffer && api_list->MaximumLength >= sizeof(WCHAR))
            api_list->Buffer[0] = 0;
        return STATUS_SUCCESS;
    }
}
typedef struct _SID_AND_ATTRIBUTES_MIN {
    void *Sid;
    ULONG Attributes;
} SID_AND_ATTRIBUTES_MIN;

typedef struct _STRING_MIN {
    USHORT Length;
    USHORT MaximumLength;
    char  *Buffer;
} STRING_MIN;

typedef struct _ACL_MIN {
    uint8_t  AclRevision;
    uint8_t  Sbz1;
    uint16_t AclSize;
    uint16_t AceCount;
    uint16_t Sbz2;
} ACL_MIN;

typedef struct _SECURITY_DESCRIPTOR_MIN {
    uint8_t  Revision;
    uint8_t  Sbz1;
    uint16_t Control;
    void    *Owner;
    void    *Group;
    ACL_MIN *Sacl;
    ACL_MIN *Dacl;
} SECURITY_DESCRIPTOR_MIN;

typedef struct _ACL_REVISION_INFORMATION_MIN {
    ULONG AclRevision;
} ACL_REVISION_INFORMATION_MIN;

#define SECURITY_DESCRIPTOR_REVISION 1
#define OWNER_SECURITY_INFORMATION   0x00000001UL
#define GROUP_SECURITY_INFORMATION   0x00000002UL
#define DACL_SECURITY_INFORMATION    0x00000004UL
#define SACL_SECURITY_INFORMATION    0x00000008UL
#define ACL_REVISION                 2
#define MIN_ACL_REVISION            ACL_REVISION
#define MAX_ACL_REVISION            4
#define AclRevisionInformation      1
#define AclSizeInformation          2
#define BASIC_SECURITY_INFORMATION_MASK \
    (OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | \
     DACL_SECURITY_INFORMATION | SACL_SECURITY_INFORMATION)

extern NTSTATUS __attribute__((stdcall)) RtlCreateSecurityDescriptor(void *, DWORD);
extern NTSTATUS __attribute__((stdcall)) RtlGetOwnerSecurityDescriptor(void *, void **, BOOLEAN *);
extern NTSTATUS __attribute__((stdcall)) RtlSetOwnerSecurityDescriptor(void *, void *, BOOLEAN);
extern NTSTATUS __attribute__((stdcall)) RtlGetGroupSecurityDescriptor(void *, void **, BOOLEAN *);
extern NTSTATUS __attribute__((stdcall)) RtlSetGroupSecurityDescriptor(void *, void *, BOOLEAN);
extern NTSTATUS __attribute__((stdcall)) RtlGetDaclSecurityDescriptor(void *, BOOLEAN *, ACL_MIN **, BOOLEAN *);
extern NTSTATUS __attribute__((stdcall)) RtlSetDaclSecurityDescriptor(void *, BOOLEAN, ACL_MIN *, BOOLEAN);
extern NTSTATUS __attribute__((stdcall)) RtlGetSaclSecurityDescriptor(void *, BOOLEAN *, ACL_MIN **, BOOLEAN *);
extern NTSTATUS __attribute__((stdcall)) RtlSetSaclSecurityDescriptor(void *, BOOLEAN, ACL_MIN *, BOOLEAN);
extern ULONG    __attribute__((stdcall)) RtlLengthSecurityDescriptor(void *);
extern NTSTATUS __attribute__((stdcall)) RtlMakeSelfRelativeSD(void *, void *, DWORD *);
extern DWORD    __attribute__((stdcall)) RtlLengthSid(void *);
extern BOOLEAN  __attribute__((stdcall)) RtlCopySid(DWORD, void *, void *);
extern BOOLEAN  __attribute__((stdcall)) RtlValidAcl(void *);
extern DWORD    __attribute__((stdcall)) RtlUnicodeStringToOemSize(const void *);
extern NTSTATUS __attribute__((stdcall)) RtlUnicodeToOemN(char *, DWORD, DWORD *, const WCHAR *, DWORD);

static NTSTATUS myos_sd_copy_fields(SECURITY_DESCRIPTOR_MIN *dst, void *src, ULONG info)
{
    NTSTATUS status;

    if (!dst || !src) return STATUS_INVALID_PARAMETER;

    if (info & OWNER_SECURITY_INFORMATION)
    {
        void *owner = NULL;
        BOOLEAN defaulted = FALSE;

        status = RtlGetOwnerSecurityDescriptor(src, &owner, &defaulted);
        if (status != STATUS_SUCCESS) return status;
        status = RtlSetOwnerSecurityDescriptor(dst, owner, defaulted);
        if (status != STATUS_SUCCESS) return status;
    }

    if (info & GROUP_SECURITY_INFORMATION)
    {
        void *group = NULL;
        BOOLEAN defaulted = FALSE;

        status = RtlGetGroupSecurityDescriptor(src, &group, &defaulted);
        if (status != STATUS_SUCCESS) return status;
        status = RtlSetGroupSecurityDescriptor(dst, group, defaulted);
        if (status != STATUS_SUCCESS) return status;
    }

    if (info & DACL_SECURITY_INFORMATION)
    {
        ACL_MIN *dacl = NULL;
        BOOLEAN present = FALSE;
        BOOLEAN defaulted = FALSE;

        status = RtlGetDaclSecurityDescriptor(src, &present, &dacl, &defaulted);
        if (status != STATUS_SUCCESS) return status;
        status = RtlSetDaclSecurityDescriptor(dst, present, dacl, defaulted);
        if (status != STATUS_SUCCESS) return status;
    }

    if (info & SACL_SECURITY_INFORMATION)
    {
        ACL_MIN *sacl = NULL;
        BOOLEAN present = FALSE;
        BOOLEAN defaulted = FALSE;

        status = RtlGetSaclSecurityDescriptor(src, &present, &sacl, &defaulted);
        if (status != STATUS_SUCCESS) return status;
        status = RtlSetSaclSecurityDescriptor(dst, present, sacl, defaulted);
        if (status != STATUS_SUCCESS) return status;
    }

    return STATUS_SUCCESS;
}

static NTSTATUS myos_sd_make_relative(SECURITY_DESCRIPTOR_MIN *abs_sd, void **out_sd, ULONG *out_len)
{
    DWORD needed = 0;
    void *buffer;
    NTSTATUS status;
    PEB_MIN *peb;
    HANDLE heap;

    if (!abs_sd || !out_sd || !out_len) return STATUS_INVALID_PARAMETER;
    *out_sd = NULL;
    *out_len = 0;

    status = RtlMakeSelfRelativeSD(abs_sd, NULL, &needed);
    if (status != STATUS_BUFFER_TOO_SMALL) return status;

    peb = RtlGetCurrentPeb();
    heap = peb ? peb->ProcessHeap : NULL;
    if (!heap) return STATUS_UNSUCCESSFUL;
    buffer = RtlAllocateHeap(heap, 0, needed);
    if (!buffer) return STATUS_NO_MEMORY;

    status = RtlMakeSelfRelativeSD(abs_sd, buffer, &needed);
    if (status != STATUS_SUCCESS)
    {
        RtlFreeHeap(heap, 0, buffer);
        return status;
    }

    *out_sd = buffer;
    *out_len = needed;
    return STATUS_SUCCESS;
}

static NTSTATUS myos_sd_build_selected(void *src, ULONG info, void **out_sd, ULONG *out_len)
{
    SECURITY_DESCRIPTOR_MIN abs_sd;
    NTSTATUS status;

    if (!src || !out_sd || !out_len) return STATUS_INVALID_PARAMETER;

    memset(&abs_sd, 0, sizeof(abs_sd));
    status = RtlCreateSecurityDescriptor(&abs_sd, SECURITY_DESCRIPTOR_REVISION);
    if (status != STATUS_SUCCESS) return status;

    status = myos_sd_copy_fields(&abs_sd, src, info & BASIC_SECURITY_INFORMATION_MASK);
    if (status != STATUS_SUCCESS) return status;

    return myos_sd_make_relative(&abs_sd, out_sd, out_len);
}

static NTSTATUS myos_sd_merge_selected(void *base_sd, void *mod_sd, ULONG info, void **out_sd, ULONG *out_len)
{
    SECURITY_DESCRIPTOR_MIN abs_sd;
    NTSTATUS status;

    if (!mod_sd || !out_sd || !out_len) return STATUS_INVALID_PARAMETER;

    memset(&abs_sd, 0, sizeof(abs_sd));
    status = RtlCreateSecurityDescriptor(&abs_sd, SECURITY_DESCRIPTOR_REVISION);
    if (status != STATUS_SUCCESS) return status;

    if (base_sd)
    {
        status = myos_sd_copy_fields(&abs_sd, base_sd, BASIC_SECURITY_INFORMATION_MASK);
        if (status != STATUS_SUCCESS) return status;
    }

    status = myos_sd_copy_fields(&abs_sd, mod_sd, info & BASIC_SECURITY_INFORMATION_MASK);
    if (status != STATUS_SUCCESS) return status;

    return myos_sd_make_relative(&abs_sd, out_sd, out_len);
}

static NTSTATUS myos_sd_create_basic(void *owner, void *group, int have_dacl, ACL_MIN *dacl,
                                     int have_sacl, ACL_MIN *sacl, void **out_sd, ULONG *out_len)
{
    SECURITY_DESCRIPTOR_MIN abs_sd;
    NTSTATUS status;

    if (!out_sd || !out_len) return STATUS_INVALID_PARAMETER;

    memset(&abs_sd, 0, sizeof(abs_sd));
    status = RtlCreateSecurityDescriptor(&abs_sd, SECURITY_DESCRIPTOR_REVISION);
    if (status != STATUS_SUCCESS) return status;

    if (owner)
    {
        status = RtlSetOwnerSecurityDescriptor(&abs_sd, owner, FALSE);
        if (status != STATUS_SUCCESS) return status;
    }
    if (group)
    {
        status = RtlSetGroupSecurityDescriptor(&abs_sd, group, FALSE);
        if (status != STATUS_SUCCESS) return status;
    }
    if (have_dacl)
    {
        status = RtlSetDaclSecurityDescriptor(&abs_sd, TRUE, dacl, FALSE);
        if (status != STATUS_SUCCESS) return status;
    }
    if (have_sacl)
    {
        status = RtlSetSaclSecurityDescriptor(&abs_sd, TRUE, sacl, FALSE);
        if (status != STATUS_SUCCESS) return status;
    }

    return myos_sd_make_relative(&abs_sd, out_sd, out_len);
}

NTSTATUS __attribute__((stdcall)) RtlCopySidAndAttributesArray(ULONG cnt, void *src, ULONG len, void *dst, void *sid, void **nextsid, ULONG *rem) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlCopySidAndAttributesArray");
    DBG_ARG_UINT("cnt", cnt);
    DBG_SEP(); DBG_ARG_HEX("src", src);
    DBG_SEP(); DBG_ARG_UINT("len", len);
    DBG_SEP(); DBG_ARG_HEX("dst", dst);
    DBG_SEP(); DBG_ARG_HEX("sid", sid);
    DBG_SEP(); DBG_ARG_HEX("nextsid", nextsid);
    DBG_SEP(); DBG_ARG_HEX("rem", rem);
    DBG_END_ARGS();
    {
        SID_AND_ATTRIBUTES_MIN *src_list = (SID_AND_ATTRIBUTES_MIN *)src;
        SID_AND_ATTRIBUTES_MIN *dst_list = (SID_AND_ATTRIBUTES_MIN *)dst;
        unsigned char *sid_cursor = (unsigned char *)sid;
        ULONG remaining = len;

        if (nextsid) *nextsid = sid;
        if (rem) *rem = len;
        if (!cnt) return STATUS_SUCCESS;
        if (!src_list || !dst_list || !sid_cursor) return STATUS_INVALID_PARAMETER;

        for (ULONG i = 0; i < cnt; ++i)
        {
            DWORD sid_len = 0;

            dst_list[i].Attributes = src_list[i].Attributes;
            dst_list[i].Sid = NULL;
            if (!src_list[i].Sid) continue;

            sid_len = RtlLengthSid(src_list[i].Sid);
            if (!sid_len) return STATUS_INVALID_PARAMETER;
            if (sid_len > remaining)
            {
                if (nextsid) *nextsid = sid_cursor;
                if (rem) *rem = remaining;
                return STATUS_BUFFER_TOO_SMALL;
            }
            if (!RtlCopySid(sid_len, sid_cursor, src_list[i].Sid))
                return STATUS_INVALID_PARAMETER;

            dst_list[i].Sid = sid_cursor;
            sid_cursor += sid_len;
            remaining -= sid_len;
        }

        if (nextsid) *nextsid = sid_cursor;
        if (rem) *rem = remaining;
        return STATUS_SUCCESS;
    }
}
NTSTATUS __attribute__((stdcall)) RtlCreateAndSetSD(void *ace, ULONG cnt, void *owner, void *group, void **sd) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlCreateAndSetSD");
    DBG_ARG_HEX("ace", ace);
    DBG_SEP(); DBG_ARG_UINT("cnt", cnt);
    DBG_SEP(); DBG_ARG_HEX("owner", owner);
    DBG_SEP(); DBG_ARG_HEX("group", group);
    DBG_SEP(); DBG_ARG_HEX("sd", sd);
    DBG_END_ARGS();
    if (!sd) return STATUS_INVALID_PARAMETER;
    if (ace || cnt) return STATUS_NOT_SUPPORTED;
    return myos_sd_create_basic(owner, group, 0, NULL, 0, NULL, sd, &(ULONG){0});
}
NTSTATUS __attribute__((stdcall)) RtlCreatePropertySet(void *a, void *b, void *c, void *d)
{
    MYOS_PROPERTY_SET *set;
    void **out_set = (void **)d;

    (void)a; (void)b; (void)c;
    if (!out_set) return STATUS_INVALID_PARAMETER;
    set = (MYOS_PROPERTY_SET *)myos_alloc(sizeof(*set));
    if (!set) return STATUS_NO_MEMORY;
    memset(set, 0, sizeof(*set));
    *out_set = set;
    return STATUS_SUCCESS;
}
void *   __attribute__((stdcall)) RtlCreateTagHeap(HANDLE heap, ULONG flags, WCHAR *tag, WCHAR *sub) { (void)heap; (void)flags; (void)tag; (void)sub; return NULL; }
NTSTATUS __attribute__((stdcall)) RtlCreateUserSecurityObject(void *ace, ULONG cnt, void *owner, void *group, BOOLEAN isdir, void *genmap, void **sd) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlCreateUserSecurityObject");
    DBG_ARG_HEX("ace", ace);
    DBG_SEP(); DBG_ARG_UINT("cnt", cnt);
    DBG_SEP(); DBG_ARG_HEX("owner", owner);
    DBG_SEP(); DBG_ARG_HEX("group", group);
    DBG_SEP(); DBG_ARG_UINT("isdir", isdir);
    DBG_SEP(); DBG_ARG_HEX("genmap", genmap);
    DBG_SEP(); DBG_ARG_HEX("sd", sd);
    DBG_END_ARGS();
    (void)isdir;
    (void)genmap;
    if (!sd) return STATUS_INVALID_PARAMETER;
    if (ace || cnt) return STATUS_NOT_SUPPORTED;
    return myos_sd_create_basic(owner, group, 0, NULL, 0, NULL, sd, &(ULONG){0});
}
BOOLEAN  __attribute__((stdcall)) RtlCutoverTimeToSystemTime(void *cutover, void *systime, void *curtime, BOOLEAN flag) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlCutoverTimeToSystemTime");
    DBG_ARG_HEX("cutover", cutover);
    DBG_SEP(); DBG_ARG_HEX("systime", systime);
    DBG_SEP(); DBG_ARG_HEX("curtime", curtime);
    DBG_SEP(); DBG_ARG_UINT("flag", flag);
    DBG_END_ARGS();
    (void)cutover; (void)systime; (void)curtime; (void)flag; return 0;
}
void     __attribute__((stdcall)) RtlDebugPrintTimes(void) {}
BOOLEAN  __attribute__((stdcall)) RtlDeleteElementGenericTableAvl(void *table, void *buf) { (void)table; (void)buf; return 0; }
NTSTATUS __attribute__((stdcall)) RtlDeleteOwnersRanges(void *list, void *owner) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlDeleteOwnersRanges");
    DBG_ARG_HEX("list", list);
    DBG_SEP(); DBG_ARG_HEX("owner", owner);
    DBG_END_ARGS();
    {
        RTL_RANGE_LIST_MIN *range_list = (RTL_RANGE_LIST_MIN *)list;
        LIST_ENTRY_S *entry;

        if (!range_list) return STATUS_INVALID_PARAMETER;
        myos_rangelist_ensure_initialized(range_list);

        entry = range_list->ListHead.Flink;
        while (entry != &range_list->ListHead)
        {
            LIST_ENTRY_S *next = entry->Flink;
            RTL_RANGE_ENTRY_MIN *current = myos_rtl_range_entry_from_link(entry);

            if (current && current->Range.Owner == owner)
            {
                myos_remove_entry_list(entry);
                if (range_list->Count) range_list->Count--;
                range_list->Stamp++;
                myos_rangelist_release_entry(current);
            }
            entry = next;
        }
        return STATUS_SUCCESS;
    }
}
NTSTATUS __attribute__((stdcall)) RtlDeleteRange(void *list, ULONG_PTR start, ULONG_PTR end, void *owner) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlDeleteRange");
    DBG_ARG_HEX("list", list);
    DBG_SEP(); DBG_ARG_UINT("start", start);
    DBG_SEP(); DBG_ARG_UINT("end", end);
    DBG_SEP(); DBG_ARG_HEX("owner", owner);
    DBG_END_ARGS();
    {
        RTL_RANGE_LIST_MIN *range_list = (RTL_RANGE_LIST_MIN *)list;
        LIST_ENTRY_S *entry;

        if (!range_list) return STATUS_INVALID_PARAMETER;
        myos_rangelist_ensure_initialized(range_list);

        entry = range_list->ListHead.Flink;
        while (entry != &range_list->ListHead)
        {
            RTL_RANGE_ENTRY_MIN *current = myos_rtl_range_entry_from_link(entry);

            if (current &&
                current->Range.Start == (unsigned long long)start &&
                current->Range.End == (unsigned long long)end &&
                current->Range.Owner == owner)
            {
                myos_remove_entry_list(entry);
                if (range_list->Count) range_list->Count--;
                range_list->Stamp++;
                myos_rangelist_release_entry(current);
                return STATUS_SUCCESS;
            }
            entry = entry->Flink;
        }
        return STATUS_RANGE_NOT_FOUND;
    }
}
NTSTATUS __attribute__((stdcall)) RtlEnumProcessHeaps(void *cb, void *param) { (void)cb; (void)param; return STATUS_SUCCESS; }
NTSTATUS __attribute__((stdcall)) RtlEnumerateProperties(void *set, ULONG flags, void *wild, void *props, ULONG *count) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlEnumerateProperties");
    DBG_ARG_HEX("set", set);
    DBG_SEP(); DBG_ARG_UINT("flags", flags);
    DBG_SEP(); DBG_ARG_HEX("wild", wild);
    DBG_SEP(); DBG_ARG_HEX("props", props);
    DBG_SEP(); DBG_ARG_HEX("count", count);
    DBG_END_ARGS();
    MYOS_PROPERTY_SET *prop_set = myos_property_set_from_handle(set);
    (void)flags; (void)wild; (void)props;
    if (!prop_set) return STATUS_INVALID_PARAMETER;
    if (count) *count = prop_set->EntryCount;
    return STATUS_SUCCESS;
}
NTSTATUS __attribute__((stdcall)) RtlExtendHeap(HANDLE heap, ULONG flags, void *base, ULONG_PTR size) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlExtendHeap");
    DBG_ARG_HEX("heap", heap);
    DBG_SEP(); DBG_ARG_UINT("flags", flags);
    DBG_SEP(); DBG_ARG_HEX("base", base);
    DBG_SEP(); DBG_ARG_UINT("size", size);
    DBG_END_ARGS();
    (void)flags;
    (void)base;
    (void)size;
    /* MyOS heaps are backed by the growable process allocator already. */
    return heap ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
void     __attribute__((stdcall)) RtlFinalReleaseOutOfProcessMemoryStream(void *stream) { (void)stream; }
NTSTATUS __attribute__((stdcall)) RtlFindRange(void *list, ULONG_PTR min, ULONG_PTR max, ULONG len, ULONG align, ULONG flags, ULONG attrs, void *owner, void *ctx, ULONG_PTR *start) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlFindRange");
    DBG_ARG_HEX("list", list);
    DBG_SEP(); DBG_ARG_UINT("min", min);
    DBG_SEP(); DBG_ARG_UINT("max", max);
    DBG_SEP(); DBG_ARG_UINT("len", len);
    DBG_SEP(); DBG_ARG_UINT("align", align);
    DBG_SEP(); DBG_ARG_UINT("flags", flags);
    DBG_SEP(); DBG_ARG_UINT("attrs", attrs);
    DBG_SEP(); DBG_ARG_HEX("owner", owner);
    DBG_SEP(); DBG_ARG_HEX("ctx", ctx);
    DBG_SEP(); DBG_ARG_HEX("start", start);
    DBG_END_ARGS();
    {
        RTL_RANGE_LIST_MIN *range_list = (RTL_RANGE_LIST_MIN *)list;
        RTL_RANGE_ENTRY_MIN *next_entry = NULL;
        LIST_ENTRY_S *entry;
        unsigned long long range_min;
        unsigned long long range_max;

        (void)flags;
        (void)attrs;
        (void)owner;
        (void)ctx;

        if (!range_list || !start) return STATUS_INVALID_PARAMETER;
        if (!align || !len) return STATUS_INVALID_PARAMETER;

        myos_rangelist_ensure_initialized(range_list);
        if (myos_list_is_empty(&range_list->ListHead))
        {
            if ((unsigned long long)max + 1 < (unsigned long long)len || max < min)
                return STATUS_RANGE_NOT_FOUND;
            *start = myos_align_down_ulong_ptr(max - (len - 1), align);
            return STATUS_SUCCESS;
        }

        entry = range_list->ListHead.Blink;
        while (entry != &range_list->ListHead)
        {
            RTL_RANGE_ENTRY_MIN *current_entry = myos_rtl_range_entry_from_link(entry);

            range_max = next_entry ? (next_entry->Range.Start ? (next_entry->Range.Start - 1) : 0) : (unsigned long long)max;
            if (range_max < (unsigned long long)min) return STATUS_RANGE_NOT_FOUND;
            if ((range_max - (unsigned long long)min) + 1 < (unsigned long long)len)
                return STATUS_RANGE_NOT_FOUND;

            range_min = myos_align_down_ulong_ptr((ULONG_PTR)(range_max - (len - 1)), align);
            if (range_min < (unsigned long long)min || (range_max - range_min) < (unsigned long long)(len - 1))
                return STATUS_RANGE_NOT_FOUND;

            if (current_entry && range_min > current_entry->Range.End)
            {
                *start = (ULONG_PTR)range_min;
                return STATUS_SUCCESS;
            }

            next_entry = current_entry;
            entry = entry->Blink;
        }

        range_max = next_entry ? (next_entry->Range.Start ? (next_entry->Range.Start - 1) : 0) : (unsigned long long)max;
        if (range_max < (unsigned long long)min) return STATUS_RANGE_NOT_FOUND;
        if ((range_max - (unsigned long long)min) + 1 < (unsigned long long)len)
            return STATUS_RANGE_NOT_FOUND;

        range_min = myos_align_down_ulong_ptr((ULONG_PTR)(range_max - (len - 1)), align);
        if (range_min < (unsigned long long)min || (range_max - range_min) < (unsigned long long)(len - 1))
            return STATUS_RANGE_NOT_FOUND;

        *start = (ULONG_PTR)range_min;
        return STATUS_SUCCESS;
    }
}
NTSTATUS __attribute__((stdcall)) RtlFlushPropertySet(void *set)
{
    return myos_property_set_from_handle(set) ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}
NTSTATUS __attribute__((stdcall)) RtlGenerate8dot3Name(void *name, BOOLEAN allow, void *ctx, void *out) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlGenerate8dot3Name");
    DBG_ARG_HEX("name", name);
    DBG_SEP(); DBG_ARG_UINT("allow", allow);
    DBG_SEP(); DBG_ARG_HEX("ctx", ctx);
    DBG_SEP(); DBG_ARG_HEX("out", out);
    DBG_END_ARGS();
    {
        UNICODE_STRING_S *src = (UNICODE_STRING_S *)name;
        UNICODE_STRING_S *dst = (UNICODE_STRING_S *)out;
        const WCHAR *buffer;
        size_t total_chars;
        size_t start = 0;
        size_t stem_end;
        size_t ext_start = (size_t)-1;
        WCHAR stem_buf[32];
        WCHAR ext_buf[8];
        WCHAR result[16];
        size_t stem_len = 0;
        size_t ext_len = 0;
        size_t result_len = 0;
        ULONG seq = 0;
        int legal_short = 1;

        if (!src || !dst || !ctx || !dst->Buffer) return STATUS_INVALID_PARAMETER;
        if (dst->MaximumLength < 24) return STATUS_BUFFER_TOO_SMALL;

        buffer = src->Buffer;
        total_chars = src->Length / sizeof(WCHAR);
        if (!buffer && total_chars) return STATUS_INVALID_PARAMETER;

        while (start < total_chars && buffer[start] == '.') start++;
        stem_end = total_chars;
        for (size_t i = start; i < total_chars; ++i)
        {
            if (buffer[i] == '.')
            {
                stem_end = i;
                ext_start = i + 1;
            }
        }
        if (ext_start >= total_chars) ext_start = (size_t)-1;

        if (stem_end <= start || stem_end - start > 8) legal_short = 0;
        if (ext_start != (size_t)-1 && total_chars - ext_start > 3) legal_short = 0;

        for (size_t i = start; i < stem_end; ++i)
        {
            WCHAR ch = buffer[i];
            if (!myos_is_shortname_direct_char(ch, allow))
            {
                legal_short = 0;
                continue;
            }
            if (stem_len < sizeof(stem_buf) / sizeof(stem_buf[0]))
                stem_buf[stem_len++] = myos_upcase_wchar(ch);
        }

        if (ext_start != (size_t)-1)
        {
            for (size_t i = ext_start; i < total_chars; ++i)
            {
                WCHAR ch = buffer[i];
                if (!myos_is_shortname_direct_char(ch, allow))
                {
                    legal_short = 0;
                    continue;
                }
                if (ext_len < sizeof(ext_buf) / sizeof(ext_buf[0]))
                    ext_buf[ext_len++] = myos_upcase_wchar(ch);
            }
        }

        if (!stem_len) legal_short = 0;

        if (!legal_short)
        {
            stem_len = 0;
            ext_len = 0;

            for (size_t i = start; i < stem_end; ++i)
            {
                WCHAR ch = myos_shortname_sanitize_char(buffer[i], allow);
                if (!ch || ch == ' ') continue;
                if (stem_len < sizeof(stem_buf) / sizeof(stem_buf[0]))
                    stem_buf[stem_len++] = ch;
            }
            if (!stem_len) stem_buf[stem_len++] = '_';

            if (ext_start != (size_t)-1)
            {
                for (size_t i = ext_start; i < total_chars; ++i)
                {
                    WCHAR ch = myos_shortname_sanitize_char(buffer[i], allow);
                    if (!ch || ch == ' ') continue;
                    if (ext_len < sizeof(ext_buf) / sizeof(ext_buf[0]))
                        ext_buf[ext_len++] = ch;
                }
            }

            seq = myos_generate_name_next_sequence(ctx);
            if (!seq || seq > 999999) return STATUS_FILE_SYSTEM_LIMITATION;
        }

        if (!seq)
        {
            for (size_t i = 0; i < stem_len && i < 8; ++i)
                result[result_len++] = stem_buf[i];
        }
        else
        {
            WCHAR digits[8];
            size_t digit_len = 0;
            ULONG value = seq;
            size_t prefix_len;

            do
            {
                digits[digit_len++] = (WCHAR)('0' + (value % 10));
                value /= 10;
            } while (value && digit_len < sizeof(digits) / sizeof(digits[0]));

            prefix_len = 8 > (digit_len + 1) ? 8 - (digit_len + 1) : 1;
            if (prefix_len > stem_len) prefix_len = stem_len;
            if (!prefix_len) prefix_len = 1;

            for (size_t i = 0; i < prefix_len; ++i)
                result[result_len++] = stem_buf[i];
            result[result_len++] = '~';
            while (digit_len) result[result_len++] = digits[--digit_len];
        }

        if (ext_len)
        {
            result[result_len++] = '.';
            for (size_t i = 0; i < ext_len && i < 3; ++i)
                result[result_len++] = ext_buf[i];
        }
        result[result_len] = 0;

        if ((result_len + 1) * sizeof(WCHAR) > dst->MaximumLength) return STATUS_BUFFER_TOO_SMALL;
        memcpy(dst->Buffer, result, (result_len + 1) * sizeof(WCHAR));
        dst->Length = (USHORT)(result_len * sizeof(WCHAR));
        return STATUS_SUCCESS;
    }
}
NTSTATUS __attribute__((stdcall)) RtlGuidToPropertySetName(GUID_S *guid, WCHAR *name)
{
    if (!guid || !name) return STATUS_INVALID_PARAMETER;
    myos_guid_to_string(guid, name);
    return STATUS_SUCCESS;
}
void     __attribute__((stdcall)) RtlInitializeContext(HANDLE process, void *ctx, void *param, void *entry, void *stack) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlInitializeContext");
    DBG_ARG_HEX("process", process);
    DBG_SEP(); DBG_ARG_HEX("ctx", ctx);
    DBG_SEP(); DBG_ARG_HEX("param", param);
    DBG_SEP(); DBG_ARG_HEX("entry", entry);
    DBG_SEP(); DBG_ARG_HEX("stack", stack);
    DBG_END_ARGS();
    (void)process; (void)ctx; (void)param; (void)entry; (void)stack;
}
NTSTATUS __attribute__((stdcall)) RtlInitializeRXact(HANDLE RootDirectory, BOOLEAN Commit, MYOS_RXACT_CONTEXT **OutContext)
{
    MYOS_RXACT_CONTEXT *ctx;

    (void)Commit;
    if (!OutContext) return STATUS_INVALID_PARAMETER;
    ctx = (MYOS_RXACT_CONTEXT *)myos_alloc(sizeof(*ctx));
    if (!ctx) return STATUS_NO_MEMORY;
    memset(ctx, 0, sizeof(*ctx));
    ctx->RootDirectory = RootDirectory;
    ctx->CanUseHandles = TRUE;
    *OutContext = ctx;
    return STATUS_SUCCESS;
}
NTSTATUS __attribute__((stdcall)) RtlNewInstanceSecurityObject(BOOLEAN parent, BOOLEAN creator, void *sd, void **newsd, void *genmap, void *token) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlNewInstanceSecurityObject");
    DBG_ARG_UINT("parent", parent);
    DBG_SEP(); DBG_ARG_UINT("creator", creator);
    DBG_SEP(); DBG_ARG_HEX("sd", sd);
    DBG_SEP(); DBG_ARG_HEX("newsd", newsd);
    DBG_SEP(); DBG_ARG_HEX("genmap", genmap);
    DBG_SEP(); DBG_ARG_HEX("token", token);
    DBG_END_ARGS();
    (void)parent;
    (void)creator;
    (void)genmap;
    (void)token;
    if (!newsd) return STATUS_INVALID_PARAMETER;
    if (!sd) return myos_sd_create_basic(NULL, NULL, 0, NULL, 0, NULL, newsd, &(ULONG){0});
    return myos_sd_build_selected(sd, BASIC_SECURITY_INFORMATION_MASK, newsd, &(ULONG){0});
}
NTSTATUS __attribute__((stdcall)) RtlNewSecurityGrantedAccess(ACCESS_MASK desired, void *result, void *self, void *token, void *genmap, void *privs) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlNewSecurityGrantedAccess");
    DBG_ARG_UINT("desired", desired);
    DBG_SEP(); DBG_ARG_HEX("result", result);
    DBG_SEP(); DBG_ARG_HEX("self", self);
    DBG_SEP(); DBG_ARG_HEX("token", token);
    DBG_SEP(); DBG_ARG_HEX("genmap", genmap);
    DBG_SEP(); DBG_ARG_HEX("privs", privs);
    DBG_END_ARGS();
    (void)self;
    (void)token;
    (void)genmap;
    (void)privs;
    if (!result) return STATUS_INVALID_PARAMETER;
    *(ACCESS_MASK *)result = desired;
    return STATUS_SUCCESS;
}
NTSTATUS __attribute__((stdcall)) RtlPropertySetNameToGuid(WCHAR *name, GUID_S *guid)
{
    if (!name || !guid) return STATUS_INVALID_PARAMETER;
    return myos_guid_from_string(name, guid) ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}
BOOLEAN  __attribute__((stdcall)) RtlProtectHeap(HANDLE heap, BOOLEAN protect) { (void)heap; (void)protect; return 0; }
NTSTATUS __attribute__((stdcall)) RtlQueryInterfaceMemoryStream(void *stream, void *RequestedIid, void **ResultObject)
{
    MYOS_RTL_MEMORY_STREAM *memstream = (MYOS_RTL_MEMORY_STREAM *)stream;

    (void)RequestedIid;
    if (!ResultObject) return STATUS_INVALID_PARAMETER;
    *ResultObject = NULL;
    if (myos_memory_stream_validate(memstream) != STATUS_SUCCESS) return STATUS_INVALID_PARAMETER;
    memstream->RefCount++;
    *ResultObject = stream;
    return STATUS_SUCCESS;
}

NTSTATUS __attribute__((stdcall)) RtlQueryProcessBackTraceInformation(MYOS_DEBUG_BUFFER *info)
{
    if (!info) return STATUS_INVALID_PARAMETER;
    if (!info->BackTraceInformation) {
        ULONG *summary = (ULONG *)myos_alloc(sizeof(*summary));
        if (!summary) return STATUS_NO_MEMORY;
        *summary = 0;
        info->BackTraceInformation = summary;
    }
    return STATUS_SUCCESS;
}

NTSTATUS __attribute__((stdcall)) RtlQueryProcessLockInformation(MYOS_DEBUG_BUFFER *info)
{
    if (!info) return STATUS_INVALID_PARAMETER;
    if (!info->LockInformation) {
        MYOS_DEBUG_LOCK_INFORMATION *lock_info =
            (MYOS_DEBUG_LOCK_INFORMATION *)myos_alloc(sizeof(*lock_info));
        if (!lock_info) return STATUS_NO_MEMORY;
        memset(lock_info, 0, sizeof(*lock_info));
        info->LockInformation = lock_info;
    }
    return STATUS_SUCCESS;
}
NTSTATUS __attribute__((stdcall)) RtlQueryProperties(void *set, ULONG cnt, void *ids, void *names, void *vals) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlQueryProperties");
    DBG_ARG_HEX("set", set);
    DBG_SEP(); DBG_ARG_UINT("cnt", cnt);
    DBG_SEP(); DBG_ARG_HEX("ids", ids);
    DBG_SEP(); DBG_ARG_HEX("names", names);
    DBG_SEP(); DBG_ARG_HEX("vals", vals);
    DBG_END_ARGS();
    MYOS_PROPERTY_SET *prop_set = myos_property_set_from_handle(set);
    ULONG *id_list = (ULONG *)ids;
    WCHAR **name_list = (WCHAR **)names;

    (void)vals;
    if (!prop_set) return STATUS_INVALID_PARAMETER;
    for (ULONG i = 0; i < cnt; ++i) {
        ULONG id = id_list ? id_list[i] : (i + 1);
        MYOS_PROPERTY_ENTRY *entry = myos_property_entry_for_id(prop_set, id, 0);
        if (name_list && name_list[i] && entry) {
            size_t len = myos_local_wcslen(entry->Name);
            for (size_t j = 0; j <= len; ++j) name_list[i][j] = entry->Name[j];
        }
    }
    return STATUS_SUCCESS;
}
NTSTATUS __attribute__((stdcall)) RtlQueryPropertyNames(void *set, ULONG cnt, void *ids, WCHAR **names) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlQueryPropertyNames");
    DBG_ARG_HEX("set", set);
    DBG_SEP(); DBG_ARG_UINT("cnt", cnt);
    DBG_SEP(); DBG_ARG_HEX("ids", ids);
    DBG_SEP(); DBG_ARG_WSTR("names", names);
    DBG_END_ARGS();
    return RtlQueryProperties(set, cnt, ids, names, NULL);
}
NTSTATUS __attribute__((stdcall)) RtlQueryPropertySet(void *set, void *info)
{
    MYOS_PROPERTY_SET *prop_set = myos_property_set_from_handle(set);

    if (!prop_set) return STATUS_INVALID_PARAMETER;
    if (info) *(ULONG *)info = prop_set->EntryCount;
    return STATUS_SUCCESS;
}
NTSTATUS __attribute__((stdcall)) RtlQuerySecurityObject(void *sd, ULONG info, void *out, ULONG len, ULONG *needed) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlQuerySecurityObject");
    DBG_ARG_HEX("sd", sd);
    DBG_SEP(); DBG_ARG_UINT("info", info);
    DBG_SEP(); DBG_ARG_HEX("out", out);
    DBG_SEP(); DBG_ARG_UINT("len", len);
    DBG_SEP(); DBG_ARG_HEX("needed", needed);
    DBG_END_ARGS();
    {
        void *relative_sd = NULL;
        ULONG relative_len = 0;
        NTSTATUS status;
        PEB_MIN *peb;
        HANDLE heap;

        if (needed) *needed = 0;
        if (!sd) return STATUS_INVALID_PARAMETER;
        peb = RtlGetCurrentPeb();
        heap = peb ? peb->ProcessHeap : NULL;
        if (!heap) return STATUS_UNSUCCESSFUL;

        status = myos_sd_build_selected(sd, info, &relative_sd, &relative_len);
        if (status != STATUS_SUCCESS) return status;

        if (needed) *needed = relative_len;
        if (len < relative_len)
        {
            RtlFreeHeap(heap, 0, relative_sd);
            return STATUS_BUFFER_TOO_SMALL;
        }
        if (!out)
        {
            RtlFreeHeap(heap, 0, relative_sd);
            return STATUS_INVALID_PARAMETER;
        }

        memcpy(out, relative_sd, relative_len);
        RtlFreeHeap(heap, 0, relative_sd);
        return STATUS_SUCCESS;
    }
}
ULONG    __attribute__((stdcall)) RtlQueryTagHeap(HANDLE heap, ULONG flags, USHORT tag, BOOLEAN reset, void *info) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlQueryTagHeap");
    DBG_ARG_HEX("heap", heap);
    DBG_SEP(); DBG_ARG_UINT("flags", flags);
    DBG_SEP(); DBG_ARG_UINT("tag", tag);
    DBG_SEP(); DBG_ARG_UINT("reset", reset);
    DBG_SEP(); DBG_ARG_HEX("info", info);
    DBG_END_ARGS();
    (void)heap; (void)flags; (void)tag; (void)reset; (void)info; return 0;
}
NTSTATUS __attribute__((stdcall)) RtlQueueApcWow64Thread(HANDLE thread, void *func, void *arg1, void *arg2, void *arg3) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlQueueApcWow64Thread");
    DBG_ARG_HEX("thread", thread);
    DBG_SEP(); DBG_ARG_HEX("func", func);
    DBG_SEP(); DBG_ARG_HEX("arg1", arg1);
    DBG_SEP(); DBG_ARG_HEX("arg2", arg2);
    DBG_SEP(); DBG_ARG_HEX("arg3", arg3);
    DBG_END_ARGS();
    extern NTSTATUS __attribute__((stdcall)) NtQueueApcThreadEx(
        HANDLE ThreadHandle, HANDLE ReserveHandle, void *ApcRoutine,
        PVOID SystemArgument1, PVOID SystemArgument2, PVOID SystemArgument3);

    return NtQueueApcThreadEx(thread, NULL, func, arg1, arg2, arg3);
}
NTSTATUS __attribute__((stdcall)) RtlReadMemoryStream(void *stream, void *buf, ULONG len, ULONG *read) {
    MYOS_RTL_MEMORY_STREAM *memstream = (MYOS_RTL_MEMORY_STREAM *)stream;
    ULONG available;
    ULONG copy_len;
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlReadMemoryStream");
    DBG_ARG_HEX("stream", stream);
    DBG_SEP(); DBG_ARG_HEX("buf", buf);
    DBG_SEP(); DBG_ARG_UINT("len", len);
    DBG_SEP(); DBG_ARG_HEX("read", read);
    DBG_END_ARGS();
    if (read) *read = 0;
    if (myos_memory_stream_validate(memstream) != STATUS_SUCCESS) return STATUS_INVALID_PARAMETER;
    if (!buf && len) return STATUS_INVALID_PARAMETER;
    if (!len) return STATUS_SUCCESS;
    available = (ULONG)(memstream->End - memstream->Current);
    copy_len = available < len ? available : len;
    if (copy_len) {
        memcpy(buf, memstream->Current, copy_len);
        memstream->Current += copy_len;
    }
    if (read) *read = copy_len;
    return STATUS_SUCCESS;
}
NTSTATUS __attribute__((stdcall)) RtlReadOutOfProcessMemoryStream(void *stream, void *buf, ULONG len, ULONG *read) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlReadOutOfProcessMemoryStream");
    DBG_ARG_HEX("stream", stream);
    DBG_SEP(); DBG_ARG_HEX("buf", buf);
    DBG_SEP(); DBG_ARG_UINT("len", len);
    DBG_SEP(); DBG_ARG_HEX("read", read);
    DBG_END_ARGS();
    return RtlReadMemoryStream(stream, buf, len, read);
}
BOOLEAN  __attribute__((stdcall)) RtlRegisterSecureMemoryCacheCallback(void *cb) { (void)cb; return 1; }
ULONG __attribute__((stdcall)) RtlReleaseMemoryStream(void *stream)
{
    MYOS_RTL_MEMORY_STREAM *memstream = (MYOS_RTL_MEMORY_STREAM *)stream;

    if (!memstream) return 0;
    if (memstream->RefCount <= 0) memstream->RefCount = 1;
    memstream->RefCount--;
    if (!memstream->RefCount && memstream->FinalRelease) memstream->FinalRelease(stream);
    return (ULONG)(memstream->RefCount < 0 ? 0 : memstream->RefCount);
}
ULONG    __attribute__((stdcall)) RtlRemoteCall(HANDLE process, HANDLE thread, void *func, ULONG argc, void **args, BOOLEAN self, BOOLEAN alert) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlRemoteCall");
    DBG_ARG_HEX("process", process);
    DBG_SEP(); DBG_ARG_HEX("thread", thread);
    DBG_SEP(); DBG_ARG_HEX("func", func);
    DBG_SEP(); DBG_ARG_UINT("argc", argc);
    DBG_SEP(); DBG_ARG_HEX("args", args);
    DBG_SEP(); DBG_ARG_UINT("self", self);
    DBG_SEP(); DBG_ARG_UINT("alert", alert);
    DBG_END_ARGS();
    {
        NTSTATUS status;
        extern NTSTATUS __attribute__((stdcall)) NtQueueApcThreadEx(
            HANDLE ThreadHandle, HANDLE ReserveHandle, void *ApcRoutine,
            PVOID SystemArgument1, PVOID SystemArgument2, PVOID SystemArgument3);
        extern NTSTATUS __attribute__((stdcall)) NtAlertThread(HANDLE ThreadHandle);

        if (!func) return STATUS_INVALID_PARAMETER;
        if (argc > 4) return STATUS_NOT_SUPPORTED;

        if (self || (myos_is_current_process_handle(process) && myos_is_current_thread_handle(thread)))
        {
            myos_invoke_remote_function(func, argc, args);
            return STATUS_SUCCESS;
        }

        if (!myos_is_current_process_handle(process)) return STATUS_NOT_SUPPORTED;
        if (argc > 3) return STATUS_NOT_SUPPORTED;

        status = NtQueueApcThreadEx(thread, NULL, func,
                                    args && argc > 0 ? args[0] : NULL,
                                    args && argc > 1 ? args[1] : NULL,
                                    args && argc > 2 ? args[2] : NULL);
        if (status == STATUS_SUCCESS && alert) NtAlertThread(thread);
        return status;
    }
}
NTSTATUS __attribute__((stdcall)) RtlRevertMemoryStream(void *stream)
{
    MYOS_RTL_MEMORY_STREAM *memstream = (MYOS_RTL_MEMORY_STREAM *)stream;

    if (myos_memory_stream_validate(memstream) != STATUS_SUCCESS) return STATUS_INVALID_PARAMETER;
    memstream->Current = memstream->Start;
    return STATUS_SUCCESS;
}
void     __attribute__((stdcall)) RtlRunDecodeUnicodeString(ULONG seed, void *str) { (void)seed; (void)str; }
void     __attribute__((stdcall)) RtlRunEncodeUnicodeString(ULONG *seed, void *str) { (void)seed; (void)str; }
NTSTATUS __attribute__((stdcall)) RtlSetInformationAcl(void *acl, void *info, ULONG len, ULONG cls) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlSetInformationAcl");
    DBG_ARG_HEX("acl", acl);
    DBG_SEP(); DBG_ARG_HEX("info", info);
    DBG_SEP(); DBG_ARG_UINT("len", len);
    DBG_SEP(); DBG_ARG_UINT("cls", cls);
    DBG_END_ARGS();
    if (!acl || !info) return STATUS_INVALID_PARAMETER;
    if (!RtlValidAcl(acl)) return STATUS_INVALID_PARAMETER;

    switch (cls)
    {
    case AclRevisionInformation:
    {
        ACL_REVISION_INFORMATION_MIN *rev = (ACL_REVISION_INFORMATION_MIN *)info;
        ACL_MIN *dst = (ACL_MIN *)acl;

        if (len < sizeof(*rev)) return STATUS_INVALID_PARAMETER;
        if (rev->AclRevision < MIN_ACL_REVISION || rev->AclRevision > MAX_ACL_REVISION)
            return STATUS_INVALID_PARAMETER;
        dst->AclRevision = (uint8_t)rev->AclRevision;
        return STATUS_SUCCESS;
    }
    case AclSizeInformation:
        return STATUS_INVALID_PARAMETER;
    default:
        return STATUS_INVALID_PARAMETER;
    }
}
NTSTATUS __attribute__((stdcall)) RtlSetProperties(void *set, ULONG cnt, void *ids, void *names, void *vals) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlSetProperties");
    DBG_ARG_HEX("set", set);
    DBG_SEP(); DBG_ARG_UINT("cnt", cnt);
    DBG_SEP(); DBG_ARG_HEX("ids", ids);
    DBG_SEP(); DBG_ARG_HEX("names", names);
    DBG_SEP(); DBG_ARG_HEX("vals", vals);
    DBG_END_ARGS();
    MYOS_PROPERTY_SET *prop_set = myos_property_set_from_handle(set);
    ULONG *id_list = (ULONG *)ids;
    WCHAR **name_list = (WCHAR **)names;

    (void)vals;
    if (!prop_set) return STATUS_INVALID_PARAMETER;
    for (ULONG i = 0; i < cnt; ++i) {
        ULONG id = id_list ? id_list[i] : (i + 1);
        MYOS_PROPERTY_ENTRY *entry = myos_property_entry_for_id(prop_set, id, 1);
        size_t max_chars;

        if (!entry) return STATUS_NO_MEMORY;
        if (!name_list || !name_list[i]) {
            entry->Name[0] = 0;
            continue;
        }
        max_chars = (sizeof(entry->Name) / sizeof(entry->Name[0])) - 1;
        for (size_t j = 0; j < max_chars && name_list[i][j]; ++j) entry->Name[j] = name_list[i][j];
        entry->Name[max_chars] = 0;
        for (size_t j = 0; j < max_chars; ++j) {
            if (!name_list[i][j]) {
                entry->Name[j] = 0;
                break;
            }
        }
    }
    return STATUS_SUCCESS;
}
NTSTATUS __attribute__((stdcall)) RtlSetPropertyClassId(void *set, GUID_S *clsid)
{
    return RtlSetPropertySetClassId(set, clsid);
}
NTSTATUS __attribute__((stdcall)) RtlSetPropertyNames(void *set, ULONG cnt, void *ids, WCHAR **names) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlSetPropertyNames");
    DBG_ARG_HEX("set", set);
    DBG_SEP(); DBG_ARG_UINT("cnt", cnt);
    DBG_SEP(); DBG_ARG_HEX("ids", ids);
    DBG_SEP(); DBG_ARG_WSTR("names", names);
    DBG_END_ARGS();
    return RtlSetProperties(set, cnt, ids, names, NULL);
}
NTSTATUS __attribute__((stdcall)) RtlSetPropertySetClassId(void *set, GUID_S *clsid)
{
    MYOS_PROPERTY_SET *prop_set = myos_property_set_from_handle(set);

    if (!prop_set || !clsid) return STATUS_INVALID_PARAMETER;
    memcpy(&prop_set->ClassId, clsid, sizeof(prop_set->ClassId));
    return STATUS_SUCCESS;
}
NTSTATUS __attribute__((stdcall)) RtlSetSecurityObject(ULONG info, void *mod, void **obj, void *genmap, void *token) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlSetSecurityObject");
    DBG_ARG_UINT("info", info);
    DBG_SEP(); DBG_ARG_HEX("mod", mod);
    DBG_SEP(); DBG_ARG_HEX("obj", obj);
    DBG_SEP(); DBG_ARG_HEX("genmap", genmap);
    DBG_SEP(); DBG_ARG_HEX("token", token);
    DBG_END_ARGS();
    (void)genmap;
    (void)token;
    if (!obj || !mod) return STATUS_INVALID_PARAMETER;
    {
        ULONG out_len = 0;
        return myos_sd_merge_selected(*obj, mod, info, obj, &out_len);
    }
}
void     __attribute__((stdcall)) RtlSetUnicodeCallouts(void *callouts) { (void)callouts; }
NTSTATUS __attribute__((stdcall)) RtlStartRXact(void *rxact)
{
    MYOS_RXACT_CONTEXT *ctx = (MYOS_RXACT_CONTEXT *)rxact;

    if (!ctx) return STATUS_INVALID_PARAMETER;
    if (ctx->Data) return STATUS_RXACT_INVALID_STATE;
    ctx->Data = (MYOS_RXACT_DATA *)myos_alloc(sizeof(*ctx->Data));
    if (!ctx->Data) return STATUS_NO_MEMORY;
    memset(ctx->Data, 0, sizeof(*ctx->Data));
    ctx->Data->BufferSize = sizeof(*ctx->Data);
    ctx->Data->CurrentSize = sizeof(*ctx->Data);
    return STATUS_SUCCESS;
}
NTSTATUS __attribute__((stdcall)) RtlUnicodeStringToCountedOemString(void *dst, void *src, BOOLEAN alloc) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlUnicodeStringToCountedOemString");
    DBG_ARG_HEX("dst", dst);
    DBG_SEP(); DBG_ARG_HEX("src", src);
    DBG_SEP(); DBG_ARG_UINT("alloc", alloc);
    DBG_END_ARGS();
    {
        STRING_MIN *oem = (STRING_MIN *)dst;
        UNICODE_STRING_S *uni = (UNICODE_STRING_S *)src;
        DWORD len;
        DWORD written = 0;
        NTSTATUS status = STATUS_SUCCESS;
        PEB_MIN *peb;
        HANDLE heap;

        if (!oem || !uni) return STATUS_INVALID_PARAMETER;
        len = RtlUnicodeStringToOemSize(uni);
        if (!len) len = 1;
        len--;
        oem->Length = (USHORT)len;

        if (alloc)
        {
            peb = RtlGetCurrentPeb();
            heap = peb ? peb->ProcessHeap : NULL;
            if (!heap) return STATUS_UNSUCCESSFUL;
            oem->MaximumLength = (USHORT)len;
            oem->Buffer = len ? (char *)RtlAllocateHeap(heap, 0, len) : NULL;
            if (len && !oem->Buffer) return STATUS_NO_MEMORY;
        }
        else if (oem->MaximumLength < len)
        {
            status = STATUS_BUFFER_OVERFLOW;
            oem->Length = oem->MaximumLength;
            if (!oem->MaximumLength) return status;
        }

        if (oem->Length)
        {
            status = RtlUnicodeToOemN(oem->Buffer, oem->Length, &written, uni->Buffer, uni->Length);
            oem->Length = (USHORT)written;
        }
        else if (alloc && !len)
        {
            oem->Buffer = NULL;
        }

        return status;
    }
}
NTSTATUS __attribute__((stdcall)) RtlUsageHeap(HANDLE heap, ULONG flags, void *info) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlUsageHeap");
    DBG_ARG_HEX("heap", heap);
    DBG_SEP(); DBG_ARG_UINT("flags", flags);
    DBG_SEP(); DBG_ARG_HEX("info", info);
    DBG_END_ARGS();
    (void)flags;
    if (!heap) return STATUS_INVALID_HANDLE;
    if (!info) return STATUS_INVALID_PARAMETER;
    {
        RTL_HEAP_USAGE_MIN *usage = (RTL_HEAP_USAGE_MIN *)info;

        /* MyOS does not expose per-block heap walking here yet; report a
         * stable empty snapshot instead of failing the caller outright. */
        memset(usage, 0, sizeof(*usage));
        usage->Length = sizeof(*usage);
        return STATUS_SUCCESS;
    }
}
BOOLEAN  __attribute__((stdcall)) RtlValidateProcessHeaps(void) { return 1; }
NTSTATUS __attribute__((stdcall)) RtlWriteMemoryStream(void *stream, void *buf, ULONG len, ULONG *written) {
    /* @DBG_AUTO@ */
    DBG_ENTER("NTDLL", "RtlWriteMemoryStream");
    DBG_ARG_HEX("stream", stream);
    DBG_SEP(); DBG_ARG_HEX("buf", buf);
    DBG_SEP(); DBG_ARG_UINT("len", len);
    DBG_SEP(); DBG_ARG_HEX("written", written);
    DBG_END_ARGS();
    MYOS_RTL_MEMORY_STREAM *memstream = (MYOS_RTL_MEMORY_STREAM *)stream;
    ULONG available;
    ULONG copy_len;

    if (written) *written = 0;
    if (myos_memory_stream_validate(memstream) != STATUS_SUCCESS) return STATUS_INVALID_PARAMETER;
    if (!buf && len) return STATUS_INVALID_PARAMETER;
    if (!len) return STATUS_SUCCESS;
    available = (ULONG)(memstream->End - memstream->Current);
    copy_len = available < len ? available : len;
    if (copy_len) {
        memmove(memstream->Current, buf, copy_len);
        memstream->Current += copy_len;
    }
    if (written) *written = copy_len;
    return (copy_len == len) ? STATUS_SUCCESS : STATUS_BUFFER_TOO_SMALL;
}
NTSTATUS __attribute__((stdcall)) RtlZeroHeap(HANDLE heap, ULONG flags) { (void)heap; (void)flags; return STATUS_SUCCESS; }

/* States of Windows other programs publish (WNF): nobody publishes any here, so nobody is ever told.  The one who asks
 * gets a token to give back. */
NTSTATUS __attribute__((stdcall)) RtlSubscribeWnfStateChangeNotification(void **subscription, uint64_t state, ULONG stamp,
                                                                         void *callback, void *context, const void *type,
                                                                         ULONG group, ULONG flags)
{
    static LONG tokens;

    (void)state; (void)stamp; (void)context; (void)type; (void)group; (void)flags;
    if (!subscription || !callback) return STATUS_INVALID_PARAMETER;
    *subscription = (void *)(ULONG_PTR)(0x10000 + 16 * __atomic_add_fetch(&tokens, 1, __ATOMIC_RELAXED));
    return STATUS_SUCCESS;
}
NTSTATUS __attribute__((stdcall)) RtlUnsubscribeWnfStateChangeNotification(void *subscription)
{
    return subscription ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

/* Windows 11 Pro answers yes, too. */
BOOLEAN __attribute__((stdcall)) RtlIsMultiSessionSku(void) { return TRUE; }

/* Wine-internal globals (DATA exports) */
extern void myos_wine_syscall_dispatcher(void);
/* Keep the public Wine dispatcher NULL during process attach so win32u's
 * DllMain does not take its Wow64 fast-path and skip gdi_init().
 * The kernel bootstrap resolves __myos_wine_syscall_dispatcher instead to
 * seed the KUSER_SHARED_DATA syscall slot at 0x7ffe1000.
 *
 * Note: __wine_unix_call_dispatcher is defined by Wine's loader.c (= NULL).
 * A runtime stub is installed from ntdll_myos_clib.c's DllMainCRTStartup. */
void *__myos_wine_syscall_dispatcher = myos_wine_syscall_dispatcher;
void *__wine_syscall_dispatcher = NULL;
void *__wine_unix_call_dispatcher_arm64ec = NULL;
void *__wine_unixlib_handle = NULL;
void *Wow64Transition = NULL;

/* MyOS: start a MyOS-native program (FILEMGR.EXE ...) from a Windows program.  A Wine process
 * starts its children in wine mode (the kernel takes the parent's mode), and a native MyOS program
 * then runs through Wine's loader without its MyOS DLLs (0xC0000135).  Like the desktop's launcher,
 * the wine mode is switched off for this one start.  Used by Wine's explorer.exe (patch 0109) to
 * hand folder windows to MyOS' File Manager.  path and args are UTF-16; returns the pid or -1. */
static int start_native_utf8(const unsigned short *s, char *d, int cap)
{
    int n = 0;
    for (; s && *s && n < cap - 4; s++) {
        unsigned int c = *s;
        if (c >= 0xD800 && c < 0xDC00 && s[1] >= 0xDC00 && s[1] < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (s[1] - 0xDC00); s++; }
        if (c < 0x80) d[n++] = (char)c;
        else if (c < 0x800) { d[n++] = (char)(0xC0 | (c >> 6)); d[n++] = (char)(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) { d[n++] = (char)(0xE0 | (c >> 12)); d[n++] = (char)(0x80 | ((c >> 6) & 0x3F)); d[n++] = (char)(0x80 | (c & 0x3F)); }
        else { d[n++] = (char)(0xF0 | (c >> 18)); d[n++] = (char)(0x80 | ((c >> 12) & 0x3F)); d[n++] = (char)(0x80 | ((c >> 6) & 0x3F)); d[n++] = (char)(0x80 | (c & 0x3F)); }
    }
    d[n] = 0;
    return n;
}
int __cdecl __myos_start_native(const unsigned short *path, const unsigned short *args)
{
    char p[1040], a[4100];
    int pid;
    if (!path || !path[0]) return -1;
    start_native_utf8(path, p, sizeof(p));
    start_native_utf8(args, a, sizeof(a));
    myos_set_wine_mode(0);
    pid = myos_start_task(p, a);
    myos_set_wine_mode(1);
    return pid;
}
