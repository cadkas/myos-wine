/*
 * NT exception handling routines
 *
 * Copyright 1999 Turchanov Sergey
 * Copyright 1999 Alexandre Julliard
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#include <assert.h>
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>

#include "ntstatus.h"
#include "windef.h"
#include "winternl.h"
#include "ddk/wdm.h"
#include "wine/exception.h"
#include "wine/list.h"
#include "wine/debug.h"
#include "excpt.h"
#include "ntdll_misc.h"
extern const char *myos_dbgenv(const char *key);   /* environment, else C:\\MYOS\\DEBUG.ENV */

/* MyOS: architecture-neutral accessors for the debug prints below */
#if defined(__aarch64__)
#define MYOS_CTX_PC(c) ((c)->Pc)
#define MYOS_CTX_SP(c) ((c)->Sp)
#else
#define MYOS_CTX_PC(c) ((c)->Rip)
#define MYOS_CTX_SP(c) ((c)->Rsp)
#endif
WINE_DEFAULT_DEBUG_CHANNEL(seh);
WINE_DECLARE_DEBUG_CHANNEL(threadname);

#ifndef MYOS_WINE_DEBUG
#define MYOS_WINE_DEBUG 0
#endif
#ifndef MYOS_WINE_EXCEPTION_DEBUG
#define MYOS_WINE_EXCEPTION_DEBUG 0
#endif

extern int myos_vmm_is_mapped( unsigned long long vaddr );
extern int myos_thread_self(void);

extern NTSTATUS ntdll_myos_debug_dispatch_exception_record( void *record_ptr, void *context_ptr,
                                                            UCHAR first_chance );
extern BOOL WINAPI ntdll_try_exception_jmp( EXCEPTION_RECORD *rec, CONTEXT *context );

typedef struct
{
    LIST_ENTRY                   entry;
    ULONG_PTR                   *count;
    void                        *unknown;
    PVECTORED_EXCEPTION_HANDLER *func;
} VECTORED_HANDLER;

static LIST_ENTRY vectored_exception_handlers = { &vectored_exception_handlers, &vectored_exception_handlers };
static LIST_ENTRY vectored_continue_handlers  = { &vectored_continue_handlers, &vectored_continue_handlers };

static RTL_CRITICAL_SECTION vectored_handlers_section;
static RTL_CRITICAL_SECTION_DEBUG critsect_debug =
{
    0, 0, &vectored_handlers_section,
    { &critsect_debug.ProcessLocksList, &critsect_debug.ProcessLocksList },
      0, 0, { (DWORD_PTR)(__FILE__ ": vectored_handlers_section") }
};
static RTL_CRITICAL_SECTION vectored_handlers_section = { &critsect_debug, -1, 0, 0, 0, 0 };

static PRTL_EXCEPTION_FILTER unhandled_exception_filter;

static void myos_log_exception_dispatch( const char *phase, EXCEPTION_RECORD *rec,
                                         CONTEXT *context, LONGLONG status )
{
    static volatile LONG log_count;
    LONG n = __sync_add_and_fetch( &log_count, 1 );

    if (n > 192) return;
    DbgPrint( "[EXC-DISPATCH] n=%ld phase=%s pid=%lu tid=%lu kthread=%d code=0x%lx flags=0x%lx addr=%p rip=0x%llx rsp=0x%llx status=0x%llx params=%lu p0=%p p1=%p\n",
              n, phase ? phase : "?",
              HandleToULong( NtCurrentTeb()->ClientId.UniqueProcess ),
              HandleToULong( NtCurrentTeb()->ClientId.UniqueThread ),
              myos_thread_self(),
              rec ? rec->ExceptionCode : 0,
              rec ? rec->ExceptionFlags : 0,
              rec ? rec->ExceptionAddress : NULL,
              context ? (unsigned long long)MYOS_CTX_PC(context) : 0,
              context ? (unsigned long long)MYOS_CTX_SP(context) : 0,
              (unsigned long long)status,
              rec ? rec->NumberParameters : 0,
              rec && rec->NumberParameters > 0 ? (void *)rec->ExceptionInformation[0] : NULL,
              rec && rec->NumberParameters > 1 ? (void *)rec->ExceptionInformation[1] : NULL );
}

static BOOL myos_exception_range_mapped( const void *ptr, SIZE_T size )
{
    ULONG_PTR start, end, page, last;

    if (!ptr || !size) return FALSE;
    start = (ULONG_PTR)ptr;
    end = start + size - 1;
    if (end < start) return FALSE;
    page = start & ~(ULONG_PTR)0xfff;
    last = end & ~(ULONG_PTR)0xfff;
    for (;;)
    {
        if (!myos_vmm_is_mapped( page )) return FALSE;
        if (page == last) return TRUE;
        page += 0x1000;
    }
}

static unsigned int myos_exception_ascii_snippet( char *out, SIZE_T out_size,
                                                  const char *str, unsigned int max_chars )
{
    unsigned int i = 0, printable = 0;

    if (!out_size) return 0;
    out[0] = 0;
    if (!str || (ULONG_PTR)str < 0x10000) return 0;

    while (i + 1 < out_size && i < max_chars)
    {
        unsigned char ch;

        if (!myos_exception_range_mapped( str + i, 1 )) break;
        ch = str[i];
        if (!ch) break;
        if (ch < 0x20 || ch > 0x7e) break;
        out[i++] = ch;
        printable++;
    }
    out[i] = 0;
    return printable >= 4 ? printable : 0;
}

static unsigned int myos_exception_wide_snippet( char *out, SIZE_T out_size,
                                                 const WCHAR *str, unsigned int max_chars )
{
    unsigned int i = 0, printable = 0;

    if (!out_size) return 0;
    out[0] = 0;
    if (!str || (ULONG_PTR)str < 0x10000) return 0;

    while (i + 1 < out_size && i < max_chars)
    {
        WCHAR ch;

        if (!myos_exception_range_mapped( str + i, sizeof(*str) )) break;
        ch = str[i];
        if (!ch) break;
        if (ch < 0x20) break;
        out[i++] = (ch <= 0x7e) ? (char)ch : '?';
        printable++;
    }
    out[i] = 0;
    return printable >= 4 ? printable : 0;
}

static void myos_exception_log_string_candidate( const char *tag, ULONG_PTR ptr )
{
    char ansi[96], wide[96];
    unsigned int ansi_len, wide_len;

    if (!ptr || ptr < 0x10000) return;
    ansi_len = myos_exception_ascii_snippet( ansi, sizeof(ansi), (const char *)ptr, 80 );
    wide_len = myos_exception_wide_snippet( wide, sizeof(wide), (const WCHAR *)ptr, 80 );
    if (ansi_len || wide_len)
    {
        DbgPrint( "[EXC-STR] %s=%p ansi=\"%s\" wide=\"%s\"\n",
                  tag, (void *)ptr, ansi_len ? ansi : "", wide_len ? wide : "" );
    }
}

static void myos_exception_log_pointer_fields( unsigned int index, ULONG_PTR ptr )
{
    unsigned int offset;

    if (!ptr || ptr < 0x10000) return;
    myos_exception_log_string_candidate( "param", ptr );
    if (!myos_exception_range_mapped( (const void *)ptr, 64 )) return;

    for (offset = 0; offset < 64; offset += sizeof(ULONG_PTR))
    {
        ULONG_PTR value = *(const ULONG_PTR *)(ptr + offset);
        char tag[32];

        if (!value || value < 0x10000) continue;
        snprintf( tag, sizeof(tag), "p%u+0x%x", index, offset );
        myos_exception_log_string_candidate( tag, value );
    }
}

static const char *debugstr_exception_code( DWORD code )
{
    switch (code)
    {
    case CONTROL_C_EXIT: return "CONTROL_C_EXIT";
    case DBG_CONTROL_C: return "DBG_CONTROL_C";
    case DBG_PRINTEXCEPTION_C: return "DBG_PRINTEXCEPTION_C";
    case DBG_PRINTEXCEPTION_WIDE_C: return "DBG_PRINTEXCEPTION_WIDE_C";
    case EXCEPTION_ACCESS_VIOLATION: return "EXCEPTION_ACCESS_VIOLATION";
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "EXCEPTION_ARRAY_BOUNDS_EXCEEDED";
    case EXCEPTION_BREAKPOINT: return "EXCEPTION_BREAKPOINT";
    case EXCEPTION_DATATYPE_MISALIGNMENT: return "EXCEPTION_DATATYPE_MISALIGNMENT";
    case EXCEPTION_FLT_DENORMAL_OPERAND: return "EXCEPTION_FLT_DENORMAL_OPERAND";
    case EXCEPTION_FLT_DIVIDE_BY_ZERO: return "EXCEPTION_FLT_DIVIDE_BY_ZERO";
    case EXCEPTION_FLT_INEXACT_RESULT: return "EXCEPTION_FLT_INEXACT_RESULT";
    case EXCEPTION_FLT_INVALID_OPERATION: return "EXCEPTION_FLT_INVALID_OPERATION";
    case EXCEPTION_FLT_OVERFLOW: return "EXCEPTION_FLT_OVERFLOW";
    case EXCEPTION_FLT_STACK_CHECK: return "EXCEPTION_FLT_STACK_CHECK";
    case EXCEPTION_FLT_UNDERFLOW: return "EXCEPTION_FLT_UNDERFLOW";
    case EXCEPTION_GUARD_PAGE: return "EXCEPTION_GUARD_PAGE";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "EXCEPTION_ILLEGAL_INSTRUCTION";
    case EXCEPTION_IN_PAGE_ERROR: return "EXCEPTION_IN_PAGE_ERROR";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "EXCEPTION_INT_DIVIDE_BY_ZERO";
    case EXCEPTION_INT_OVERFLOW: return "EXCEPTION_INT_OVERFLOW";
    case EXCEPTION_INVALID_DISPOSITION: return "EXCEPTION_INVALID_DISPOSITION";
    case EXCEPTION_INVALID_HANDLE: return "EXCEPTION_INVALID_HANDLE";
    case EXCEPTION_NONCONTINUABLE_EXCEPTION: return "EXCEPTION_NONCONTINUABLE_EXCEPTION";
    case EXCEPTION_PRIV_INSTRUCTION: return "EXCEPTION_PRIV_INSTRUCTION";
    case EXCEPTION_SINGLE_STEP: return "EXCEPTION_SINGLE_STEP";
    case EXCEPTION_STACK_OVERFLOW: return "EXCEPTION_STACK_OVERFLOW";
    case EXCEPTION_WINE_ASSERTION: return "EXCEPTION_WINE_ASSERTION";
    case EXCEPTION_WINE_CXX_EXCEPTION: return "EXCEPTION_WINE_CXX_EXCEPTION";
    case EXCEPTION_WINE_NAME_THREAD: return "EXCEPTION_WINE_NAME_THREAD";
    case EXCEPTION_WINE_STUB: return "EXCEPTION_WINE_STUB";
    case RPC_S_SERVER_UNAVAILABLE: return "RPC_S_SERVER_UNAVAILABLE";
    }
    return "unknown";
}


static VECTORED_HANDLER *add_vectored_handler( LIST_ENTRY *handler_list, ULONG first,
                                               PVECTORED_EXCEPTION_HANDLER func )
{
    VECTORED_HANDLER *handler = RtlAllocateHeap( GetProcessHeap(), 0, sizeof(*handler) + sizeof(*handler->count) );
    if (handler)
    {
        handler->func = RtlEncodePointer( func );
        handler->count = (ULONG_PTR *)(handler + 1);
        *handler->count = 1;
        RtlEnterCriticalSection( &vectored_handlers_section );
        if (first) InsertHeadList( handler_list, &handler->entry );
        else InsertTailList( handler_list, &handler->entry );
        RtlLeaveCriticalSection( &vectored_handlers_section );
    }
    return handler;
}


static ULONG remove_vectored_handler( LIST_ENTRY *handler_list, VECTORED_HANDLER *handler )
{
    PLIST_ENTRY mark, entry;
    ULONG ret = FALSE;

    RtlEnterCriticalSection( &vectored_handlers_section );
    mark = handler_list;
    for (entry = mark->Flink; entry != mark; entry = entry->Flink)
    {
        VECTORED_HANDLER *curr_handler = CONTAINING_RECORD( entry, VECTORED_HANDLER, entry );
        if (curr_handler == handler)
        {
            if (!--*curr_handler->count) RemoveEntryList( entry );
            else handler = NULL;  /* don't free it yet */
            ret = TRUE;
            break;
        }
    }
    RtlLeaveCriticalSection( &vectored_handlers_section );
    if (ret) RtlFreeHeap( GetProcessHeap(), 0, handler );
    return ret;
}


/**********************************************************************
 *           call_vectored_handlers
 *
 * Call the vectored handlers chain.
 */
static LONG call_vectored_handlers( EXCEPTION_RECORD *rec, CONTEXT *context )
{
    LONG ret = EXCEPTION_CONTINUE_SEARCH;
    EXCEPTION_POINTERS except_ptrs;
    PVECTORED_EXCEPTION_HANDLER func;
    VECTORED_HANDLER *handler, *to_free = NULL;
    PLIST_ENTRY mark, entry;

    except_ptrs.ExceptionRecord = rec;
    except_ptrs.ContextRecord = context;

    RtlEnterCriticalSection( &vectored_handlers_section );

    mark = &vectored_exception_handlers;
    entry = mark->Flink;
    while (entry != mark)
    {
        handler = CONTAINING_RECORD( entry, VECTORED_HANDLER, entry );
        ++*handler->count;
        func = RtlDecodePointer( handler->func );
        RtlLeaveCriticalSection( &vectored_handlers_section );
        RtlFreeHeap( GetProcessHeap(), 0, to_free );
        to_free = NULL;

        TRACE( "calling handler at %p code=%lx flags=%lx\n",
               func, rec->ExceptionCode, rec->ExceptionFlags );
        ret = func( &except_ptrs );
        TRACE( "handler at %p returned %lx\n", func, ret );

        RtlEnterCriticalSection( &vectored_handlers_section );
        entry = entry->Flink;
        if (!--*handler->count)  /* removed during execution */
        {
            RemoveEntryList( &handler->entry );
            to_free = handler;
        }
        if (ret == EXCEPTION_CONTINUE_EXECUTION) break;
    }
    RtlLeaveCriticalSection( &vectored_handlers_section );
    RtlFreeHeap( GetProcessHeap(), 0, to_free );
    return ret;
}


/* MyOS: a guard page of the thread's own stack.  Windows' kernel grows a thread's stack when the
 * guard page below its committed part is touched (MiCheckForUserStackOverflow) and the program
 * never sees the fault; MyOS's kernel reports every guard page as STATUS_GUARD_PAGE_VIOLATION.
 * Stacks the kernel made grow without guard pages, but a program that brings its own stack - the
 * Cygwin / MSYS2 runtime moves every thread to a stack it reserved, with three guard pages, and
 * CreateFiber stacks have one - got SIGBUS / a crash at its first deep call.  The rest of the
 * stack reservation is committed here (lazily, it costs nothing until touched), guard pages still
 * below the hit page lose their guard flag, StackLimit follows and the access is repeated.  The
 * two bottom pages stay uncommitted, so a real overflow still faults. */
static BOOL myos_grow_stack_on_guard( EXCEPTION_RECORD *rec )
{
    TEB *teb = NtCurrentTeb();
    char *low = teb->DeallocationStack, *base = teb->Tib.StackBase, *page, *p;
    MEMORY_BASIC_INFORMATION mbi;
    SIZE_T size;
    void *addr;
    ULONG old;

    if (rec->ExceptionCode != STATUS_GUARD_PAGE_VIOLATION || rec->NumberParameters < 2) return FALSE;
    page = (char *)(rec->ExceptionInformation[1] & ~(ULONG_PTR)0xfff);
    if (!low || !base || page < low + 0x2000 || page >= base) return FALSE;
    /* committed pages right below the hit page (more guard pages): protection only */
    for (p = page - 0x1000; p >= low + 0x2000; p -= 0x1000)
    {
        if (NtQueryVirtualMemory( NtCurrentProcess(), p, MemoryBasicInformation, &mbi, sizeof(mbi), NULL ) ||
            mbi.State != MEM_COMMIT)
            break;
        addr = p;
        size = 0x1000;
        NtProtectVirtualMemory( NtCurrentProcess(), &addr, &size, PAGE_READWRITE, &old );
    }
    /* below them, down to the two bottom pages: commit */
    if (p >= low + 0x2000)
    {
        addr = low + 0x2000;
        size = p + 0x1000 - (low + 0x2000);
        if (NtAllocateVirtualMemory( NtCurrentProcess(), &addr, 0, &size, MEM_COMMIT, PAGE_READWRITE ))
            return FALSE;
    }
    teb->Tib.StackLimit = low + 0x2000;
    return TRUE;
}

/*******************************************************************
 *		dispatch_exception
 */
static int myos_note_stuck_hw_fault( DWORD code, ULONG64 pc, ULONG64 sp, ULONG_PTR fault_addr )
{
    static struct {
        int tid;
        DWORD code;
        ULONG64 pc;
        ULONG64 sp;
        ULONG_PTR addr;
        unsigned int count;
    } slots[16];
    static volatile LONG lock;
    int tid = myos_thread_self();
    int hit = 0;

    while (__sync_lock_test_and_set( &lock, 1 )) {}
    {
        int i, free_idx = -1, idx = -1;
        for (i = 0; i < 16; i++)
        {
            if (slots[i].tid == tid) { idx = i; break; }
            if (slots[i].tid == 0 && free_idx < 0) free_idx = i;
        }
        if (idx < 0) idx = (free_idx >= 0) ? free_idx : (tid & 15);
        if (slots[idx].tid == tid && slots[idx].code == code &&
            slots[idx].pc == pc && slots[idx].sp == sp && slots[idx].addr == fault_addr)
        {
            if (++slots[idx].count >= 64)
            {
                slots[idx].count = 0;
                hit = 1;
            }
        }
        else
        {
            slots[idx].tid = tid;
            slots[idx].code = code;
            slots[idx].pc = pc;
            slots[idx].sp = sp;
            slots[idx].addr = fault_addr;
            slots[idx].count = 1;
        }
    }
    __sync_lock_release( &lock );
    return hit;
}

#include "../../../ntdll_myos/ntdll_myos_unimpl.h"

/* MyOS: a program has called a function Wine only has the name of.  The placeholder raises EXCEPTION_WINE_STUB (libs/winecrt0/stub.c); instead of ending the
 * program the call returns to it with "not supported" (ntdll_myos_unimpl.h).  The way out: RaiseException, the library's __wine_spec_unimplemented_stub, on
 * x86-64 the placeholder itself (sub $0x28,%rsp; load the two names; call - and nothing behind it; on ARM64 it jumps). */
static BOOL step_out( CONTEXT *ctx )
{
    DWORD64 base = 0, frame = 0;
    void *data = NULL;
    RUNTIME_FUNCTION *func;
#if defined(__aarch64__) && !defined(__arm64ec__)
    DWORD64 pc = ctx->Pc;

    if (ctx->ContextFlags & CONTEXT_UNWOUND_TO_CALL) pc -= 4;
    if (!(func = RtlLookupFunctionEntry( pc, &base, NULL ))) ctx->Pc = ctx->Lr;
    else RtlVirtualUnwind( UNW_FLAG_NHANDLER, base, pc, func, ctx, &data, &frame, NULL );
    ctx->ContextFlags |= CONTEXT_UNWOUND_TO_CALL;
#else
    if (!(func = RtlLookupFunctionEntry( ctx->Rip, &base, NULL )))
    {
        ctx->Rip = *(DWORD64 *)ctx->Rsp;
        ctx->Rsp += 8;
    }
    else RtlVirtualUnwind( UNW_FLAG_NHANDLER, base, ctx->Rip, func, ctx, &data, &frame, NULL );
#endif
    return MYOS_CTX_PC(ctx) != 0;
}

static void answer_for_missing_function( const EXCEPTION_RECORD *rec, const CONTEXT *context )
{
    extern LONG myos_stub_log_count( const char *name, void *ret_addr );
    const char *dll = (const char *)rec->ExceptionInformation[0], *name = (const char *)rec->ExceptionInformation[1];
    CONTEXT ctx = *context;
    void *library, *at;
    ULONG last;
    ULONG_PTR answer;
    LONG n;
    int i;

    if (rec->NumberParameters < 2 || !RtlPcToFileHeader( (void *)dll, &library )) return;
    for (i = 0; i < 4; i++)
    {
        if (!step_out( &ctx )) return;
        if (RtlPcToFileHeader( (void *)(ULONG_PTR)MYOS_CTX_PC(&ctx), &at ) && at == library) break;
    }
    if (i == 4 || !step_out( &ctx )) return;
#if !defined(__aarch64__) || defined(__arm64ec__)
    {
        const BYTE *p = (const BYTE *)ctx.Rip - 23;
        if (p[0] != 0x48 || p[1] != 0x83 || p[2] != 0xec || p[3] != 0x28 || p[4] != 0x48 || p[5] != 0x8d || p[6] != 0x0d || p[11] != 0x48 || p[18] != 0xe8) return;
        ctx.Rsp += 0x28;
        ctx.Rip = *(DWORD64 *)ctx.Rsp;
        ctx.Rsp += 8;
    }
#endif
    answer = unimpl_answer( dll, name, &last );
    if (last) RtlSetLastWin32Error( last );
    if ((n = myos_stub_log_count( name, (void *)(ULONG_PTR)MYOS_CTX_PC(&ctx) )) <= 3)
    {
        if ((ULONG_PTR)name >> 16) ERR( "%p calls %s.%s, which Wine does not have: answered with %Ix%s\n", (void *)(ULONG_PTR)MYOS_CTX_PC(&ctx), dll, name, answer, n == 3 ? " (no more lines for this one)" : "" );
        else ERR( "%p calls %s.%u, which Wine does not have: answered with %Ix%s\n", (void *)(ULONG_PTR)MYOS_CTX_PC(&ctx), dll, (USHORT)(ULONG_PTR)name, answer, n == 3 ? " (no more lines for this one)" : "" );
    }
#if defined(__aarch64__) && !defined(__arm64ec__)
    ctx.X0 = answer;
#else
    ctx.Rax = answer;
#endif
    NtContinue( &ctx, FALSE );
}

NTSTATUS WINAPI dispatch_exception( EXCEPTION_RECORD *rec, CONTEXT *context )
{
    NTSTATUS status;
    DWORD i;

    if (myos_grow_stack_on_guard( rec )) return NtContinue( context, FALSE );
    if (rec->ExceptionCode == EXCEPTION_WINE_STUB) answer_for_missing_function( rec, context );       /* comes back only when it cannot */

    {   /* MyOS: set MYOS_EXC_TRACE=1 - every exception at its first dispatch with the stack of the throw
         * (a runtime that catches and rethrows hides where its error came from; first 40 per process) */
        extern const char *myos_getenv( const char *key );
        extern void myos_log_first_chance( void *rec, void *context );
        extern int myos_bp_exception( void *rec, void *context );
        static int exc_trace = -1;
        static unsigned int exc_logged;
        if (myos_bp_exception( rec, context )) return NtContinue( context, FALSE );   /* MYOS_BP logging breakpoint */
        if (exc_trace < 0)
        {   /* 1 = the first 40, a larger number = that many (a program that throws a lot before the interesting one) */
            const char *e = myos_dbgenv( "MYOS_EXC_TRACE" );
            int n = 0;
            while (e && *e >= '0' && *e <= '9') n = n * 10 + (*e++ - '0');
            exc_trace = n == 1 ? 40 : n;
        }
        if (exc_trace && exc_logged < (unsigned int)exc_trace)
        {   /* MYOS_EXC_CODE=c0000005: only exceptions with that code (a runtime that throws hundreds of
             * its own exceptions changes its timing under a full trace) */
            static unsigned int only_code, only_known;
            if (!only_known)
            {
                const char *c = myos_dbgenv( "MYOS_EXC_CODE" );
                only_known = 1;
                for (; c && *c; c++)
                {
                    unsigned int d = (*c >= '0' && *c <= '9') ? *c - '0' : (*c >= 'a' && *c <= 'f') ? *c - 'a' + 10 :
                                     (*c >= 'A' && *c <= 'F') ? *c - 'A' + 10 : 16;
                    if (d > 15) break;
                    only_code = only_code * 16 + d;
                }
            }
            if (!only_code || rec->ExceptionCode == only_code) { exc_logged++; myos_log_first_chance( rec, context ); }
        }
    }

    if (ntdll_try_exception_jmp( rec, context ))
    {
        myos_log_exception_dispatch( "jmp-handled", rec, context, STATUS_SUCCESS );
        return STATUS_SUCCESS;
    }

    myos_log_exception_dispatch( "first", rec, context, 0 );

    switch (rec->ExceptionCode)
    {
    case EXCEPTION_WINE_STUB:
        if (rec->ExceptionInformation[1] >> 16)
            MESSAGE( "wine: Call from %p to unimplemented function %s.%s, aborting\n",
                     rec->ExceptionAddress,
                     (char *)rec->ExceptionInformation[0], (char *)rec->ExceptionInformation[1] );
        else
            MESSAGE( "wine: Call from %p to unimplemented function %s.%u, aborting\n",
                     rec->ExceptionAddress,
                     (char *)rec->ExceptionInformation[0], (USHORT)rec->ExceptionInformation[1] );
        break;

    case EXCEPTION_WINE_NAME_THREAD:
        if (rec->ExceptionInformation[0] == 0x1000)
        {
            const char *name = (char *)rec->ExceptionInformation[1];
            DWORD tid = (DWORD)rec->ExceptionInformation[2];

            if (tid == -1 || tid == GetCurrentThreadId())
                WARN_(threadname)( "Thread renamed to %s\n", debugstr_a(name) );
            else
                WARN_(threadname)( "Thread ID %04lx renamed to %s\n", tid, debugstr_a(name) );
            set_native_thread_name( tid, name );
        }
        break;

    case DBG_PRINTEXCEPTION_C:
        WARN( "%s\n", debugstr_an((char *)rec->ExceptionInformation[1], rec->ExceptionInformation[0] - 1) );
        break;

    case DBG_PRINTEXCEPTION_WIDE_C:
        WARN( "%s\n", debugstr_wn((WCHAR *)rec->ExceptionInformation[1], rec->ExceptionInformation[0] - 1) );
        break;

    case STATUS_ASSERTION_FAILURE:
        ERR( "assertion failure exception\n" );
        break;

    default:
        if (MYOS_WINE_EXCEPTION_DEBUG && !TRACE_ON(seh))
        {
            unsigned int myos_i;

            DbgPrint( "[EXC-WINE] pid=%lu tid=%lu kthread=%d code=0x%lx flags=0x%lx addr=%p rip=0x%llx rsp=0x%llx first=1\n",
                      HandleToULong( NtCurrentTeb()->ClientId.UniqueProcess ),
                      HandleToULong( NtCurrentTeb()->ClientId.UniqueThread ),
                      myos_thread_self(), rec->ExceptionCode,
                      rec->ExceptionFlags, rec->ExceptionAddress,
                      context ? (unsigned long long)MYOS_CTX_PC(context) : 0,
                      context ? (unsigned long long)MYOS_CTX_SP(context) : 0 );
            DbgPrint( "[EXC-PARAMS] count=%lu\n", rec->NumberParameters );
            for (myos_i = 0; myos_i < min( EXCEPTION_MAXIMUM_PARAMETERS, rec->NumberParameters ); myos_i++)
            {
                ULONG_PTR value = rec->ExceptionInformation[myos_i];

                DbgPrint( "[EXC-PARAM] %u=%p\n", myos_i, (void *)value );
                myos_exception_log_pointer_fields( myos_i, value );
            }
            WARN( "%s exception (code=%lx) raised\n",
                  debugstr_exception_code(rec->ExceptionCode), rec->ExceptionCode );
        }
        break;
    }

    TRACE( "code=%lx (%s) flags=%lx addr=%p\n",
           rec->ExceptionCode, debugstr_exception_code(rec->ExceptionCode),
           rec->ExceptionFlags, rec->ExceptionAddress );
    for (i = 0; i < min( EXCEPTION_MAXIMUM_PARAMETERS, rec->NumberParameters ); i++)
        TRACE( " info[%ld]=%p\n", i, (void *)rec->ExceptionInformation[i] );
    TRACE_CONTEXT( context );

    status = ntdll_myos_debug_dispatch_exception_record( rec, context, TRUE );
    if (status == DBG_CONTINUE || status == DBG_EXCEPTION_HANDLED)
    {
        myos_log_exception_dispatch( "debug-handled", rec, context, status );
        NtContinue( context, FALSE );
    }

    if (call_vectored_handlers( rec, context ) == EXCEPTION_CONTINUE_EXECUTION)
    {
        myos_log_exception_dispatch( "vectored-handled", rec, context, STATUS_SUCCESS );
        NtContinue( context, FALSE );
    }

    {
        ULONG64 prev_pc = context ? MYOS_CTX_PC(context) : 0;
        ULONG64 prev_sp = context ? MYOS_CTX_SP(context) : 0;
        status = call_seh_handlers( rec, context );
        if (status == STATUS_SUCCESS)
        {
            /* Guard against buggy SEH handlers (e.g. V8's UnhandledExceptionCallback
             * returning Win32 EXCEPTION_CONTINUE_SEARCH (0) as NT ExceptionContinueExecution (0))
             * that resume an unfixed hardware fault at the exact same PC/SP/address forever. */
            if (context &&
                (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION ||
                 rec->ExceptionCode == EXCEPTION_ILLEGAL_INSTRUCTION ||
                 rec->ExceptionCode == EXCEPTION_PRIV_INSTRUCTION ||
                 rec->ExceptionCode == EXCEPTION_INT_DIVIDE_BY_ZERO) &&
                MYOS_CTX_PC(context) == prev_pc &&
                MYOS_CTX_SP(context) == prev_sp)
            {
                ULONG_PTR fault_addr = (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
                                        rec->NumberParameters >= 2) ? rec->ExceptionInformation[1] : 0;
                if (myos_note_stuck_hw_fault( rec->ExceptionCode, prev_pc, prev_sp, fault_addr ))
                {
                    myos_log_exception_dispatch( "seh-stuck-loop", rec, context, STATUS_UNHANDLED_EXCEPTION );
                    status = STATUS_UNHANDLED_EXCEPTION;
                }
            }
            if (status == STATUS_SUCCESS)
            {
                myos_log_exception_dispatch( "seh-handled", rec, context, status );
                NtContinue( context, FALSE );
            }
        }
    }

    myos_log_exception_dispatch( "first-unhandled", rec, context, status );

    if (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION)
    {
        DbgPrint( "[EXC-WINE] first-chance not handled status=0x%lx code=0x%lx addr=%p rip=0x%llx rsp=0x%llx params=%lu p0=%p p1=%p\n",
                  status, rec->ExceptionCode, rec->ExceptionAddress,
                  context ? (unsigned long long)MYOS_CTX_PC(context) : 0,
                  context ? (unsigned long long)MYOS_CTX_SP(context) : 0,
                  rec->NumberParameters,
                  rec->NumberParameters > 0 ? (void *)rec->ExceptionInformation[0] : NULL,
                  rec->NumberParameters > 1 ? (void *)rec->ExceptionInformation[1] : NULL );
    }

    /* MyOS: Don't call RtlRaiseStatus here — it creates a new exception that
     * re-enters dispatch_exception, causing an infinite loop when call_seh_handlers
     * returns an error (e.g., because RtlLookupFunctionEntry fails).
     * Instead, always fall through to second-chance NtRaiseException. */
    return NtRaiseException( rec, context, FALSE );
}


#if defined(__WINE_PE_BUILD) && !defined(__i386__)

/*******************************************************************
 *		user_callback_handler
 *
 * Exception handler for KiUserCallbackDispatcher.
 */
EXCEPTION_DISPOSITION WINAPI user_callback_handler( EXCEPTION_RECORD *record, void *frame,
                                                    CONTEXT *context, void *dispatch )
{
    if (!(record->ExceptionFlags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND)))
    {
        ERR( "ignoring exception %lx\n", record->ExceptionCode );
        RtlUnwind( frame, KiUserCallbackDispatcherReturn, record, ULongToPtr(record->ExceptionCode) );
    }
    return ExceptionContinueSearch;
}

#else

/*******************************************************************
 *		dispatch_user_callback
 *
 * Implementation of KiUserCallbackDispatcher.
 */
NTSTATUS WINAPI dispatch_user_callback( void *args, ULONG len, ULONG id )
{
    NTSTATUS status;

    __TRY
    {
        KERNEL_CALLBACK_PROC func = NtCurrentTeb()->Peb->KernelCallbackTable[id];
        status = func( args, len );
    }
    __EXCEPT_ALL
    {
        status = GetExceptionCode();
        ERR( "ignoring exception %lx\n", status );
    }
    __ENDTRY
    return status;
}

#endif


/*******************************************************************
 *		raise_status
 *
 * Implementation of RtlRaiseStatus with a specific exception record.
 */
void DECLSPEC_NORETURN raise_status( NTSTATUS status, EXCEPTION_RECORD *rec )
{
    EXCEPTION_RECORD ExceptionRec;

    ExceptionRec.ExceptionCode    = status;
    ExceptionRec.ExceptionFlags   = EXCEPTION_NONCONTINUABLE;
    ExceptionRec.ExceptionRecord  = rec;
    ExceptionRec.NumberParameters = 0;
    for (;;) RtlRaiseException( &ExceptionRec );  /* never returns */
}


/***********************************************************************
 *            RtlRaiseStatus  (NTDLL.@)
 *
 * Raise an exception with ExceptionCode = status
 */
void DECLSPEC_NORETURN WINAPI RtlRaiseStatus( NTSTATUS status )
{
    raise_status( status, NULL );
}


/*******************************************************************
 *		KiRaiseUserExceptionDispatcher  (NTDLL.@)
 */
NTSTATUS WINAPI KiRaiseUserExceptionDispatcher(void)
{
    DWORD code = NtCurrentTeb()->ExceptionCode;
    EXCEPTION_RECORD rec = { code };
    RtlRaiseException( &rec );
    return code;
}


/*******************************************************************
 *         RtlAddVectoredContinueHandler   (NTDLL.@)
 */
PVOID WINAPI RtlAddVectoredContinueHandler( ULONG first, PVECTORED_EXCEPTION_HANDLER func )
{
    return add_vectored_handler( &vectored_continue_handlers, first, func );
}


/*******************************************************************
 *         RtlRemoveVectoredContinueHandler   (NTDLL.@)
 */
ULONG WINAPI RtlRemoveVectoredContinueHandler( PVOID handler )
{
    return remove_vectored_handler( &vectored_continue_handlers, handler );
}


/*******************************************************************
 *         RtlAddVectoredExceptionHandler   (NTDLL.@)
 */
PVOID WINAPI DECLSPEC_HOTPATCH RtlAddVectoredExceptionHandler( ULONG first, PVECTORED_EXCEPTION_HANDLER func )
{
    return add_vectored_handler( &vectored_exception_handlers, first, func );
}


/*******************************************************************
 *         RtlRemoveVectoredExceptionHandler   (NTDLL.@)
 */
ULONG WINAPI RtlRemoveVectoredExceptionHandler( PVOID handler )
{
    return remove_vectored_handler( &vectored_exception_handlers, handler );
}


/*******************************************************************
 *         RtlSetUnhandledExceptionFilter   (NTDLL.@)
 */
void WINAPI RtlSetUnhandledExceptionFilter( PRTL_EXCEPTION_FILTER filter )
{
    unhandled_exception_filter = filter;
}


/*******************************************************************
 *         call_unhandled_exception_filter
 */
LONG WINAPI call_unhandled_exception_filter( PEXCEPTION_POINTERS eptr )
{
    if (!unhandled_exception_filter) return EXCEPTION_CONTINUE_SEARCH;
    return unhandled_exception_filter( eptr );
}

/*******************************************************************
 *         call_unhandled_exception_handler
 */
EXCEPTION_DISPOSITION WINAPI call_unhandled_exception_handler( EXCEPTION_RECORD *rec, void *frame,
                                                               CONTEXT *context, void *dispatch )
{
    EXCEPTION_POINTERS ep = { rec, context };
    LONG filter_result = call_unhandled_exception_filter( &ep );

    myos_log_exception_dispatch( "top-filter", rec, context, filter_result );

    switch (filter_result)
    {
    case EXCEPTION_CONTINUE_SEARCH:
        return ExceptionContinueSearch;
    case EXCEPTION_CONTINUE_EXECUTION:
        return ExceptionContinueExecution;
    case EXCEPTION_EXECUTE_HANDLER:
        break;
    }
    myos_log_exception_dispatch( "top-terminate", rec, context, rec ? rec->ExceptionCode : 0 );
    NtTerminateProcess( GetCurrentProcess(), rec->ExceptionCode );
    return ExceptionContinueExecution;
}


/*************************************************************
 *            _assert
 */
void DECLSPEC_NORETURN __cdecl _assert( const char *str, const char *file, unsigned int line )
{
    ERR( "%s:%u: Assertion failed %s\n", file, line, debugstr_a(str) );
    RtlRaiseStatus( EXCEPTION_WINE_ASSERTION );
}


/*************************************************************
 *            __wine_spec_unimplemented_stub
 *
 * ntdll-specific implementation to avoid depending on kernel functions.
 * Can be removed once ntdll.spec no longer contains stubs.
 */
void __cdecl __wine_spec_unimplemented_stub( const char *module, const char *function )
{
    /* MyOS: log and return instead of raising NONCONTINUABLE exception.
     * On real Wine, this would show a dialog and abort. On MyOS, we don't
     * have full SEH dispatch for NONCONTINUABLE exceptions, so just warn
     * and let the caller proceed with an undefined return value. */
    if (function && ((ULONG_PTR)function >> 16))
        MESSAGE( "wine: Call from %p to unimplemented function %s.%s, continuing\n",
                 __builtin_return_address(0), module, function );
    else
        MESSAGE( "wine: Call from %p to unimplemented function %s.%u, continuing\n",
                 __builtin_return_address(0), module, (USHORT)(ULONG_PTR)function );
}


/*************************************************************
 *            IsBadStringPtrA
 *
 * IsBadStringPtrA replacement for ntdll, to catch exception in debug traces.
 */
BOOL DECLSPEC_NOINLINE WINAPI IsBadStringPtrA( LPCSTR str, UINT_PTR max )
{
    if (!str) return TRUE;
    __TRY
    {
        volatile const char *p = str;
        while (p != str + max) if (!*p++) break;
    }
    __EXCEPT_PAGE_FAULT
    {
        return TRUE;
    }
    __ENDTRY
    return FALSE;
}

/*************************************************************
 *            IsBadStringPtrW
 *
 * IsBadStringPtrW replacement for ntdll, to catch exception in debug traces.
 */
BOOL DECLSPEC_NOINLINE WINAPI IsBadStringPtrW( LPCWSTR str, UINT_PTR max )
{
    if (!str) return TRUE;
    __TRY
    {
        volatile const WCHAR *p = str;
        while (p != str + max) if (!*p++) break;
    }
    __EXCEPT_PAGE_FAULT
    {
        return TRUE;
    }
    __ENDTRY
    return FALSE;
}

#ifdef __i386__
__ASM_STDCALL_IMPORT(IsBadStringPtrA,8)
__ASM_STDCALL_IMPORT(IsBadStringPtrW,8)
#else
__ASM_GLOBAL_IMPORT(IsBadStringPtrA)
__ASM_GLOBAL_IMPORT(IsBadStringPtrW)
#endif


/*************************************************************************
 *		RtlCaptureStackBackTrace (NTDLL.@)
 */
USHORT WINAPI RtlCaptureStackBackTrace( ULONG skip, ULONG count, void **buffer, ULONG *hash_ret )
{
    ULONG i, ret, hash;

    TRACE( "(%lu, %lu, %p, %p)\n", skip, count, buffer, hash_ret );

    skip++;  /* skip our own frame */
    ret = RtlWalkFrameChain( buffer, count + skip, skip << 8 );
    if (hash_ret)
    {
        for (i = hash = 0; i < ret; i++) hash += (ULONG_PTR)buffer[i];
        *hash_ret = hash;
    }
    return ret;
}


/*************************************************************************
 *		RtlGetCallersAddress (NTDLL.@)
 */
void WINAPI RtlGetCallersAddress( void **caller, void **parent )
{
    void *buffer[2];
    ULONG count = ARRAY_SIZE(buffer), skip = 2;  /* skip our frame and the parent */

    count = RtlWalkFrameChain( buffer, count + skip, skip << 8 );
    *caller = count > 0 ? buffer[0] : NULL;
    *parent = count > 1 ? buffer[1] : NULL;
}


/**********************************************************************
 *              RtlGetEnabledExtendedFeatures   (NTDLL.@)
 */
ULONG64 WINAPI RtlGetEnabledExtendedFeatures(ULONG64 feature_mask)
{
    return user_shared_data->XState.EnabledFeatures & feature_mask;
}

struct context_copy_range
{
    ULONG start;
    ULONG flag;
};

static const struct context_copy_range copy_ranges_amd64[] =
{
    {0x38, 0x1}, {0x3a, 0x4}, { 0x42, 0x1}, { 0x48, 0x10}, { 0x78,  0x2}, { 0x98, 0x1},
    {0xa0, 0x2}, {0xf8, 0x1}, {0x100, 0x8}, {0x2a0,    0}, {0x4b0, 0x10}, {0x4d0,   0}
};

static const struct context_copy_range copy_ranges_x86[] =
{
    {  0x4, 0x10}, {0x1c, 0x8}, {0x8c, 0x4}, {0x9c, 0x2}, {0xb4, 0x1}, {0xcc, 0x20}, {0x1ec, 0},
    {0x2cc,    0},
};

static const struct context_parameters
{
    ULONG arch_flag;
    ULONG supported_flags;
    ULONG context_size;    /* sizeof(CONTEXT) */
    ULONG legacy_size;     /* Legacy context size */
    ULONG context_ex_size; /* sizeof(CONTEXT_EX) */
    ULONG alignment;       /* Used when computing size of context. */
    ULONG true_alignment;  /* Used for actual alignment. */
    ULONG flags_offset;
    const struct context_copy_range *copy_ranges;
}
arch_context_parameters[] =
{
    {
        CONTEXT_AMD64,
        0xd8000000 | CONTEXT_AMD64_ALL | CONTEXT_AMD64_XSTATE,
        sizeof(AMD64_CONTEXT),
        sizeof(AMD64_CONTEXT),
        0x20,
        7,
        TYPE_ALIGNMENT(AMD64_CONTEXT) - 1,
        offsetof(AMD64_CONTEXT,ContextFlags),
        copy_ranges_amd64
    },
    {
        CONTEXT_i386,
        0xd8000000 | CONTEXT_I386_ALL | CONTEXT_I386_XSTATE,
        sizeof(I386_CONTEXT),
        offsetof(I386_CONTEXT,ExtendedRegisters),
        0x18,
        3,
        TYPE_ALIGNMENT(I386_CONTEXT) - 1,
        offsetof(I386_CONTEXT,ContextFlags),
        copy_ranges_x86
    },
};

static const struct context_parameters *context_get_parameters( ULONG context_flags )
{
    unsigned int i;

    for (i = 0; i < ARRAY_SIZE(arch_context_parameters); ++i)
    {
        if (context_flags & arch_context_parameters[i].arch_flag)
            return context_flags & ~arch_context_parameters[i].supported_flags ? NULL : &arch_context_parameters[i];
    }
    return NULL;
}

/* offset is from the start of XSAVE_AREA_HEADER. */
static int next_compacted_xstate_offset( int off, UINT64 compaction_mask, int feature_idx )
{
    const UINT64 feature_mask = (UINT64)1 << feature_idx;

    if (compaction_mask & feature_mask) off += user_shared_data->XState.Features[feature_idx].Size;
    if (user_shared_data->XState.AlignedFeatures & (feature_mask << 1))
        off = (off + 63) & ~63;
    return off;
}

/* size includes XSAVE_AREA_HEADER but not XSAVE_FORMAT (legacy save area). */
static int xstate_get_compacted_size( UINT64 mask )
{
    UINT64 compaction_mask;
    unsigned int i;
    int off;

    compaction_mask = ((UINT64)1 << 63) | mask;
    mask >>= 2;
    off = sizeof(XSAVE_AREA_HEADER);
    i = 2;
    while (mask)
    {
        if (mask == 1) return off + user_shared_data->XState.Features[i].Size;
        off = next_compacted_xstate_offset( off, compaction_mask, i );
        mask >>= 1;
        ++i;
    }
    return off;
}

static int xstate_get_size( UINT64 mask )
{
    unsigned int i;

    mask >>= 2;
    if (!mask) return sizeof(XSAVE_AREA_HEADER);
    i = 2;
    while (mask != 1)
    {
        mask >>= 1;
        ++i;
    }
    return user_shared_data->XState.Features[i].Offset + user_shared_data->XState.Features[i].Size - sizeof(XSAVE_FORMAT);
}

/**********************************************************************
 *              RtlGetExtendedContextLength2    (NTDLL.@)
 */
NTSTATUS WINAPI RtlGetExtendedContextLength2( ULONG context_flags, ULONG *length, ULONG64 compaction_mask )
{
    const struct context_parameters *p;
    ULONG64 supported_mask;
    ULONG64 size;

    TRACE( "context_flags %#lx, length %p, compaction_mask %s.\n", context_flags, length,
            wine_dbgstr_longlong(compaction_mask) );

    if (!(p = context_get_parameters( context_flags )))
        return STATUS_INVALID_PARAMETER;

    if (!(context_flags & 0x40))
    {
        *length = p->context_size + p->context_ex_size + p->alignment;
        return STATUS_SUCCESS;
    }

    if (!(supported_mask = RtlGetEnabledExtendedFeatures( ~(ULONG64)0) ))
        return STATUS_NOT_SUPPORTED;

    size = p->context_size + p->context_ex_size + 63;

    compaction_mask &= supported_mask & ~(ULONG64)3;
    if (user_shared_data->XState.CompactionEnabled) size += xstate_get_compacted_size( compaction_mask );
    else if (compaction_mask)                       size += xstate_get_size( compaction_mask );
    else                                            size += sizeof(XSAVE_AREA_HEADER);

    *length = size;
    return STATUS_SUCCESS;
}


/**********************************************************************
 *              RtlGetExtendedContextLength    (NTDLL.@)
 */
NTSTATUS WINAPI RtlGetExtendedContextLength( ULONG context_flags, ULONG *length )
{
    return RtlGetExtendedContextLength2( context_flags, length, ~(ULONG64)0 );
}


/**********************************************************************
 *              RtlInitializeExtendedContext2    (NTDLL.@)
 */
NTSTATUS WINAPI RtlInitializeExtendedContext2( void *context, ULONG context_flags, CONTEXT_EX **context_ex,
        ULONG64 compaction_mask )
{
    const struct context_parameters *p;
    ULONG64 supported_mask = 0;
    CONTEXT_EX *c_ex;

    TRACE( "context %p, context_flags %#lx, context_ex %p, compaction_mask %s.\n",
            context, context_flags, context_ex, wine_dbgstr_longlong(compaction_mask));

    if (!(p = context_get_parameters( context_flags )))
        return STATUS_INVALID_PARAMETER;

    if ((context_flags & 0x40) && !(supported_mask = RtlGetEnabledExtendedFeatures( ~(ULONG64)0 )))
        return STATUS_NOT_SUPPORTED;

    context = (void *)(((ULONG_PTR)context + p->true_alignment) & ~(ULONG_PTR)p->true_alignment);
    *(ULONG *)((BYTE *)context + p->flags_offset) = context_flags;

    *context_ex = c_ex = (CONTEXT_EX *)((BYTE *)context + p->context_size);
    c_ex->Legacy.Offset = c_ex->All.Offset = -(LONG)p->context_size;
    c_ex->Legacy.Length = context_flags & 0x20 ? p->context_size : p->legacy_size;

    if (context_flags & 0x40)
    {
        XSTATE *xs;

        compaction_mask &= supported_mask;

        xs = (XSTATE *)(((ULONG_PTR)c_ex + p->context_ex_size + 63) & ~(ULONG_PTR)63);

        c_ex->XState.Offset = (ULONG_PTR)xs - (ULONG_PTR)c_ex;
        compaction_mask &= supported_mask;

        if (user_shared_data->XState.CompactionEnabled) c_ex->XState.Length = xstate_get_compacted_size( compaction_mask );
        else if (compaction_mask & ~(ULONG64)3)         c_ex->XState.Length = xstate_get_size( compaction_mask );
        else                                            c_ex->XState.Length = sizeof(XSAVE_AREA_HEADER);

        memset( xs, 0, c_ex->XState.Length );
        if (user_shared_data->XState.CompactionEnabled)
            xs->CompactionMask = ((ULONG64)1 << 63) | compaction_mask;

        c_ex->All.Length = p->context_size + c_ex->XState.Offset + c_ex->XState.Length;
    }
    else
    {
        c_ex->XState.Offset = 25; /* According to the tests, it is just 25 if CONTEXT_XSTATE is not specified. */
        c_ex->XState.Length = 0;
        c_ex->All.Length = p->context_size + 24; /* sizeof(CONTEXT_EX) minus 8 alignment bytes on x64. */
    }

    return STATUS_SUCCESS;
}


/**********************************************************************
 *              RtlInitializeExtendedContext    (NTDLL.@)
 */
NTSTATUS WINAPI RtlInitializeExtendedContext( void *context, ULONG context_flags, CONTEXT_EX **context_ex )
{
    return RtlInitializeExtendedContext2( context, context_flags, context_ex, ~(ULONG64)0 );
}


/**********************************************************************
 *              RtlLocateExtendedFeature2    (NTDLL.@)
 */
void * WINAPI RtlLocateExtendedFeature2( CONTEXT_EX *context_ex, ULONG feature_id,
        XSTATE_CONFIGURATION *xstate_config, ULONG *length )
{
    UINT64 feature_mask = (ULONG64)1 << feature_id;
    XSAVE_AREA_HEADER *xs;
    unsigned int offset, i;

    TRACE( "context_ex %p, feature_id %lu, xstate_config %p, length %p.\n",
            context_ex, feature_id, xstate_config, length );

    if (!xstate_config)
    {
        FIXME( "NULL xstate_config.\n" );
        return NULL;
    }

    if (xstate_config != &user_shared_data->XState)
    {
        FIXME( "Custom xstate configuration is not supported.\n" );
        return NULL;
    }

    if (feature_id < 2 || feature_id >= 64)
        return NULL;

    xs = (XSAVE_AREA_HEADER *)((BYTE *)context_ex + context_ex->XState.Offset);

    if (length)
        *length = xstate_config->Features[feature_id].Size;

    if (xstate_config->CompactionEnabled)
    {
        if (!(xs->CompactionMask & feature_mask)) return NULL;
        offset = sizeof(XSAVE_AREA_HEADER);
        for (i = 2; i < feature_id; ++i)
            offset = next_compacted_xstate_offset( offset, xs->CompactionMask, i );
    }
    else
    {
        if (!(feature_mask & xstate_config->EnabledFeatures)) return NULL;
        offset = xstate_config->Features[feature_id].Offset - sizeof(XSAVE_FORMAT);
    }

    if (context_ex->XState.Length < offset + xstate_config->Features[feature_id].Size)
        return NULL;

    return (BYTE *)xs + offset;
}


/**********************************************************************
 *              RtlLocateExtendedFeature    (NTDLL.@)
 */
void * WINAPI RtlLocateExtendedFeature( CONTEXT_EX *context_ex, ULONG feature_id,
        ULONG *length )
{
    return RtlLocateExtendedFeature2( context_ex, feature_id, &user_shared_data->XState, length );
}

/**********************************************************************
 *              RtlLocateLegacyContext      (NTDLL.@)
 */
void * WINAPI RtlLocateLegacyContext( CONTEXT_EX *context_ex, ULONG *length )
{
    if (length)
        *length = context_ex->Legacy.Length;

    return (BYTE *)context_ex + context_ex->Legacy.Offset;
}

/**********************************************************************
 *              RtlSetExtendedFeaturesMask  (NTDLL.@)
 */
void WINAPI RtlSetExtendedFeaturesMask( CONTEXT_EX *context_ex, ULONG64 feature_mask )
{
    XSTATE *xs = (XSTATE *)((BYTE *)context_ex + context_ex->XState.Offset);

    xs->Mask = RtlGetEnabledExtendedFeatures( feature_mask ) & ~(ULONG64)3;
}


/**********************************************************************
 *              RtlGetExtendedFeaturesMask  (NTDLL.@)
 */
ULONG64 WINAPI RtlGetExtendedFeaturesMask( CONTEXT_EX *context_ex )
{
    XSTATE *xs = (XSTATE *)((BYTE *)context_ex + context_ex->XState.Offset);

    return xs->Mask & ~(ULONG64)3;
}


static void context_copy_ranges( BYTE *d, DWORD context_flags, BYTE *s, const struct context_parameters *p )
{
    const struct context_copy_range *range;
    unsigned int start;

    *((ULONG *)(d + p->flags_offset)) |= context_flags;

    start = 0;
    range = p->copy_ranges;
    do
    {
        if (range->flag & context_flags)
        {
            if (!start)
                start = range->start;
        }
        else if (start)
        {
            memcpy( d + start, s + start, range->start - start );
            start = 0;
        }
    }
    while (range++->start != p->context_size);
}


/***********************************************************************
 *              RtlCopyContext  (NTDLL.@)
 */
NTSTATUS WINAPI RtlCopyContext( CONTEXT *dst, DWORD context_flags, CONTEXT *src )
{
    DWORD context_size, arch_flag, flags_offset, dst_flags, src_flags;
    static const DWORD arch_mask = CONTEXT_i386 | CONTEXT_AMD64;
    const struct context_parameters *p;
    BYTE *d, *s;

    TRACE("dst %p, context_flags %#lx, src %p.\n", dst, context_flags, src);

    if (context_flags & 0x40 && !RtlGetEnabledExtendedFeatures( ~(ULONG64)0 )) return STATUS_NOT_SUPPORTED;

    arch_flag = context_flags & arch_mask;
    switch (arch_flag)
    {
    case CONTEXT_i386:
        context_size = sizeof( I386_CONTEXT );
        flags_offset = offsetof( I386_CONTEXT, ContextFlags );
        break;
    case CONTEXT_AMD64:
        context_size = sizeof( AMD64_CONTEXT );
        flags_offset = offsetof( AMD64_CONTEXT, ContextFlags );
        break;
    default:
        return STATUS_INVALID_PARAMETER;
    }

    d = (BYTE *)dst;
    s = (BYTE *)src;
    dst_flags = *(DWORD *)(d + flags_offset);
    src_flags = *(DWORD *)(s + flags_offset);

    if ((dst_flags & arch_mask) != arch_flag || (src_flags & arch_mask) != arch_flag)
        return STATUS_INVALID_PARAMETER;

    context_flags &= src_flags;
    if (context_flags & ~dst_flags & 0x40) return STATUS_BUFFER_OVERFLOW;

    if (context_flags & 0x40)
        return RtlCopyExtendedContext( (CONTEXT_EX *)(d + context_size), context_flags,
                                       (CONTEXT_EX *)(s + context_size) );

    if (!(p = context_get_parameters( context_flags )))
        return STATUS_INVALID_PARAMETER;

    context_copy_ranges( d, context_flags, s, p );
    return STATUS_SUCCESS;
}


/**********************************************************************
 *              RtlCopyExtendedContext      (NTDLL.@)
 */
NTSTATUS WINAPI RtlCopyExtendedContext( CONTEXT_EX *dst, ULONG context_flags, CONTEXT_EX *src )
{
    const struct context_parameters *p;
    XSAVE_AREA_HEADER *dst_xs, *src_xs;
    ULONG64 feature_mask;
    unsigned int i, off, size;

    TRACE( "dst %p, context_flags %#lx, src %p.\n", dst, context_flags, src );

    if (!(p = context_get_parameters( context_flags )))
        return STATUS_INVALID_PARAMETER;

    if (!(feature_mask = RtlGetEnabledExtendedFeatures( ~(ULONG64)0 )) && context_flags & 0x40)
        return STATUS_NOT_SUPPORTED;

    context_copy_ranges( RtlLocateLegacyContext( dst, NULL ), context_flags, RtlLocateLegacyContext( src, NULL ), p );

    if (!(context_flags & 0x40))
        return STATUS_SUCCESS;

    if (dst->XState.Length < sizeof(XSAVE_AREA_HEADER))
        return STATUS_BUFFER_OVERFLOW;

    dst_xs = (XSAVE_AREA_HEADER *)((BYTE *)dst + dst->XState.Offset);
    src_xs = (XSAVE_AREA_HEADER *)((BYTE *)src + src->XState.Offset);

    memset(dst_xs, 0, sizeof(XSAVE_AREA_HEADER));
    dst_xs->Mask = (src_xs->Mask & ~(ULONG64)3) & feature_mask;
    dst_xs->CompactionMask = user_shared_data->XState.CompactionEnabled
            ? ((ULONG64)1 << 63) | (src_xs->CompactionMask & feature_mask) : 0;


    if (dst_xs->CompactionMask) feature_mask &= dst_xs->CompactionMask;
    feature_mask = dst_xs->Mask >> 2;

    i = 2;
    off = sizeof(XSAVE_AREA_HEADER);
    while (1)
    {
        if (feature_mask & 1)
        {
            if (!dst_xs->CompactionMask) off = user_shared_data->XState.Features[i].Offset - sizeof(XSAVE_FORMAT);
            size = user_shared_data->XState.Features[i].Size;
            if (src->XState.Length < off + size || dst->XState.Length < off + size) break;
            memcpy( (BYTE *)dst_xs + off, (BYTE *)src_xs + off, size );
        }
        if (!(feature_mask >>= 1)) break;
        if (dst_xs->CompactionMask) off = next_compacted_xstate_offset( off, dst_xs->CompactionMask, i);
        ++i;
    }
    return STATUS_SUCCESS;
}
