/*
 * Go-betweens for interfaces of the Windows Runtime that nobody has described
 *
 * Copyright 2026 Christian Kassler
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

/* MyOS (0337): Windows makes a proxy for every interface of the Windows Runtime out of its metadata.  Without one nothing that belongs to an apartment of its own could be
 * called from outside: an agile reference failed, and C++/WinRT then calls the object from wherever it is.  WinUI's lists were told so on the thread of the input that
 * dragging had ended (RPC_E_WRONG_THREAD) and stayed in the middle of it for ever.
 *
 * Inside of one process nothing has to be packed: the arguments lie on the stack of the caller, and the caller waits.  So one table of functions does for all interfaces.
 * Every entry says its number, and the function of this number is called in the apartment of the object, with the arguments as they are.  (Objects among the arguments
 * are handed on as they are; those of the runtime itself may be called from everywhere.)  Objects of the multithreaded apartment need none of this, everybody gets the
 * object itself.
 *
 * Between processes, and for interfaces of the old COM without a proxy, everything stays as it was.  Probe: build/apptest/apps/betwapt.c (the same answers as Windows 11). */

#include <stdarg.h>

#define COBJMACROS

#include "windef.h"
#include "winbase.h"
#include "winuser.h"
#include "ctxtcall.h"
#include "inspectable.h"

#include "combase_private.h"

#include "wine/asm.h"
#include "wine/debug.h"
#include "wine/list.h"

WINE_DEFAULT_DEBUG_CHANNEL(ole);

static const CLSID CLSID_between = { 0x4d594f53, 0x0337, 0x4c4b, { 0x9a, 0x11, 0x5a, 0x6b, 0x0d, 0x21, 0x77, 0x02 } };

#if !defined(__arm64ec__) && (defined(__x86_64__) || defined(__i386__) || defined(__aarch64__))

#define BETWEEN_SLOTS 512       /* more functions than any interface has; also in the assembly below */

struct face                     /* one interface of an object of another apartment */
{
    const void *vtbl;
    struct between *whole;
    struct face *next;
    IID iid;
    IUnknown *real;             /* with a reference; its functions are called at home only */
    BYTE taken[32];             /* i386: how many words the functions take from the stack, 0 = not seen yet */
};

struct between
{
    IMarshal IMarshal_iface;
    LONG refs;                  /* of its faces, its marshaler and what lies in streams */
    struct list entry;
    IUnknown *object;
    IContextCallback *home;     /* its apartment; NULL = the multithreaded one */
    ULONG_PTR token;
    struct face *faces;         /* one more is put in front, none is ever taken away */
    struct face unknown;        /* what it is as IUnknown: this never changes */
};

struct marshalled               /* what lies in a stream */
{
    struct between *between;
    DWORD pid;
    DWORD flags;
};

static CRITICAL_SECTION between_cs;
static CRITICAL_SECTION_DEBUG between_cs_debug =
{
    0, 0, &between_cs,
    { &between_cs_debug.ProcessLocksList, &between_cs_debug.ProcessLocksList },
    0, 0, { (DWORD_PTR)(__FILE__ ": between_cs") }
};
static CRITICAL_SECTION between_cs = { &between_cs_debug, -1, 0, 0, 0, 0 };
static struct list between_objects = LIST_INIT(between_objects);

extern const void *const between_vtbl[];

/* ---- at home ---- */

static BOOL at_home(const struct between *between)
{
    ULONG_PTR token;

    return !between->home || (SUCCEEDED(CoGetContextToken(&token)) && token == between->token);
}

static void run_at_home(struct between *between, PFNCONTEXTCALL func, void *arg)
{
    ComCallData data = { 0, 0, arg };

    if (at_home(between))
        func(&data);
    else
        IContextCallback_ContextCallback(between->home, func, &data, &IID_IUnknown, 0, NULL);
}

struct question
{
    IUnknown *object;
    const IID *iid;
    void *answer;
    HRESULT hr;
};

static HRESULT CALLBACK ask_at_home(ComCallData *data)
{
    struct question *question = data->pUserDefined;

    question->hr = IUnknown_QueryInterface(question->object, question->iid, &question->answer);
    return S_OK;
}

/* everything is given back there, too */
static void let_go(void *arg)
{
    struct between *between = arg;
    struct face *face, *next;

    for (face = between->faces; face; face = next)
    {
        next = face->next;
        IUnknown_Release(face->real);
        free(face);
    }
    IUnknown_Release(between->object);
    if (between->home)
        IContextCallback_Release(between->home);
    free(between);
}

/* ---- the object ---- */

static ULONG between_addref(struct between *between)
{
    return InterlockedIncrement(&between->refs);
}

static ULONG between_release(struct between *between)
{
    ULONG refs;

    EnterCriticalSection(&between_cs);
    if (!(refs = InterlockedDecrement(&between->refs)))
        list_remove(&between->entry);
    LeaveCriticalSection(&between_cs);

    if (!refs && between->home)
        context_post(between->home, let_go, between);
    else if (!refs)
        let_go(between);
    return refs;
}

static struct face *face_of(struct between *between, REFIID iid)
{
    struct face *face;

    if (IsEqualIID(iid, &IID_IUnknown))
        return &between->unknown;
    for (face = ReadPointerAcquire((void *const volatile *)&between->faces); face; face = face->next)
        if (IsEqualIID(iid, &face->iid))
            return face;
    return NULL;
}

/* with between_cs held; the reference of real goes over, unless there is such a face already */
static struct face *face_add(struct between *between, REFIID iid, IUnknown *real, BOOL *used)
{
    struct face *face;

    *used = FALSE;
    if ((face = face_of(between, iid)) || !(face = calloc(1, sizeof(*face))))
        return face;
    face->vtbl = between_vtbl;
    face->whole = between;
    face->iid = *iid;
    face->real = real;
    face->next = between->faces;
    WritePointerRelease((void *volatile *)&between->faces, face);
    *used = TRUE;
    return face;
}

static void release_interface(void *arg)
{
    IUnknown_Release((IUnknown *)arg);
}

static HRESULT between_query(struct between *between, REFIID iid, void **out)
{
    struct question question = { between->object, iid, NULL, RPC_E_SERVER_DIED_DNE };
    struct face *face;
    BOOL used;

    if (!out)
        return E_POINTER;
    *out = NULL;
    if (IsEqualIID(iid, &IID_IMarshal))
    {
        between_addref(between);
        *out = &between->IMarshal_iface;
        return S_OK;
    }
    if (IsEqualIID(iid, &IID_IAgileObject) || IsEqualIID(iid, &IID_INoMarshal))
        return E_NOINTERFACE;
    if (!(face = face_of(between, iid)))
    {
        run_at_home(between, ask_at_home, &question);
        if (FAILED(question.hr))
            return question.hr;
        EnterCriticalSection(&between_cs);
        face = face_add(between, iid, question.answer, &used);
        LeaveCriticalSection(&between_cs);
        if (!used && between->home)
            context_post(between->home, release_interface, question.answer);
        else if (!used)
            release_interface(question.answer);
        if (!face)
            return E_OUTOFMEMORY;
    }
    between_addref(between);
    *out = face;
    return S_OK;
}

/* ---- a call ---- */

struct call
{
    struct face *face;
    unsigned int slot;
    void **args;                /* [0] = the face */
    double *fl;                 /* x86-64, ARM64: the arguments in floating point registers */
    void **stack;               /* ARM64: those on the stack */
    SIZE_T taken;               /* i386: what the function took from the stack */
    HRESULT hr;
    BOOL done;
};

extern HRESULT CDECL between_invoke(void *func, void *object, struct call *call);

static HRESULT CALLBACK call_at_home(ComCallData *data)
{
    struct call *call = data->pUserDefined;
    IUnknown *real = call->face->real;

    call->hr = between_invoke((*(void ***)real)[call->slot], real, call);
    call->done = TRUE;
    return S_OK;
}

/* i386: the caller expects that the arguments are taken from the stack, also when the function could not be called.  The end of the function says how many. */
static SIZE_T arguments_of(const BYTE *func)
{
    unsigned int i;

    for (i = 0; i < 4000 && !((ULONG_PTR)(func + i) & 0xfff ? IsBadReadPtr(func + i, 3) : IsBadReadPtr(func + i, 1)); i++)
        if (func[i] == 0xc2 && !func[i + 2] && func[i + 1] && !(func[i + 1] & 3) && func[i + 1] <= 80)
            return func[i + 1];
    return 3 * sizeof(void *);
}

HRESULT CDECL between_engine(unsigned int slot, void **args, double *fl, void **stack, SIZE_T *taken)
{
    struct call call = { args[0], slot, args, fl, stack };
    struct face *face = args[0];

    if (slot < 3)
    {
        if (taken)
            *taken = (slot ? 1 : 3) * sizeof(void *);
        if (!slot)
            return between_query(face->whole, args[1], args[2]);
        return slot == 1 ? between_addref(face->whole) : between_release(face->whole);
    }

    TRACE("%p (%s), function %u.\n", face, debugstr_guid(&face->iid), slot);
    run_at_home(face->whole, call_at_home, &call);
    if (taken)
    {
        if (call.done && slot < ARRAY_SIZE(face->taken))
            face->taken[slot] = call.taken / sizeof(void *);
        if (call.done)
            *taken = call.taken;
        else if (slot < ARRAY_SIZE(face->taken) && face->taken[slot])
            *taken = face->taken[slot] * sizeof(void *);
        else
            *taken = arguments_of((*(const BYTE ***)face->real)[slot]);
    }
    return call.done ? call.hr : RPC_E_SERVER_DIED_DNE;
}

#if defined(__x86_64__)

C_ASSERT(offsetof(struct call, args) == 16);
C_ASSERT(offsetof(struct call, fl) == 24);

__ASM_GLOBAL_FUNC( between_common,
                   "movq %rcx,8(%rsp)\n\t"
                   "movq %rdx,16(%rsp)\n\t"
                   "movq %r8,24(%rsp)\n\t"
                   "movq %r9,32(%rsp)\n\t"
                   "subq $0x58,%rsp\n\t"
                   __ASM_SEH(".seh_stackalloc 0x58\n\t")
                   __ASM_SEH(".seh_endprologue\n\t")
                   __ASM_CFI(".cfi_adjust_cfa_offset 0x58\n\t")
                   "movsd %xmm1,0x38(%rsp)\n\t"
                   "movsd %xmm2,0x40(%rsp)\n\t"
                   "movsd %xmm3,0x48(%rsp)\n\t"
                   "movl %eax,%ecx\n\t"
                   "leaq 0x60(%rsp),%rdx\n\t"
                   "leaq 0x30(%rsp),%r8\n\t"
                   "xorl %r9d,%r9d\n\t"
                   "movq %r9,0x20(%rsp)\n\t"
                   "call " __ASM_NAME("between_engine") "\n\t"
                   "addq $0x58,%rsp\n\t"
                   __ASM_CFI(".cfi_adjust_cfa_offset -0x58\n\t")
                   "ret" )

/* sixteen more arguments than those in registers go along */
__ASM_GLOBAL_FUNC( between_invoke,
                   "pushq %rbp\n\t"
                   __ASM_SEH(".seh_pushreg %rbp\n\t")
                   __ASM_CFI(".cfi_adjust_cfa_offset 8\n\t")
                   __ASM_CFI(".cfi_rel_offset %rbp,0\n\t")
                   "movq %rsp,%rbp\n\t"
                   __ASM_SEH(".seh_setframe %rbp,0\n\t")
                   __ASM_CFI(".cfi_def_cfa_register %rbp\n\t")
                   "pushq %rsi\n\t"
                   __ASM_SEH(".seh_pushreg %rsi\n\t")
                   __ASM_CFI(".cfi_rel_offset %rsi,-8\n\t")
                   "pushq %rdi\n\t"
                   __ASM_SEH(".seh_pushreg %rdi\n\t")
                   __ASM_CFI(".cfi_rel_offset %rdi,-16\n\t")
                   "subq $0xa0,%rsp\n\t"
                   __ASM_SEH(".seh_stackalloc 0xa0\n\t")
                   __ASM_SEH(".seh_endprologue\n\t")
                   "movq %rcx,%rax\n\t"
                   "movq %rdx,%r10\n\t"
                   "movq 24(%r8),%r9\n\t"       /* call->fl */
                   "movq 16(%r8),%r8\n\t"       /* call->args */
                   "movsd 8(%r9),%xmm1\n\t"
                   "movsd 16(%r9),%xmm2\n\t"
                   "movsd 24(%r9),%xmm3\n\t"
                   "leaq 32(%r8),%rsi\n\t"
                   "leaq 0x20(%rsp),%rdi\n\t"
                   "movl $16,%ecx\n\t"
                   "cld\n\t"
                   "rep; movsq\n\t"
                   "movq 24(%r8),%r9\n\t"
                   "movq 8(%r8),%rdx\n\t"
                   "movq 16(%r8),%r8\n\t"
                   "movq %r10,%rcx\n\t"
                   "call *%rax\n\t"
                   "leaq -16(%rbp),%rsp\n\t"
                   "popq %rdi\n\t"
                   "popq %rsi\n\t"
                   "popq %rbp\n\t"
                   "ret" )

#define BETWEEN_STUB    "movl $between_slot,%eax\n\tjmp " __ASM_NAME("between_common")
#define BETWEEN_POINTER ".quad "

#elif defined(__i386__)

C_ASSERT(offsetof(struct call, args) == 8);
C_ASSERT(offsetof(struct call, taken) == 20);

__ASM_GLOBAL_FUNC( between_common,
                   "pushl %ebp\n\t"
                   __ASM_CFI(".cfi_adjust_cfa_offset 4\n\t")
                   __ASM_CFI(".cfi_rel_offset %ebp,0\n\t")
                   "movl %esp,%ebp\n\t"
                   __ASM_CFI(".cfi_def_cfa_register %ebp\n\t")
                   "subl $4,%esp\n\t"
                   "leal -4(%ebp),%ecx\n\t"
                   "pushl %ecx\n\t"
                   "pushl $0\n\t"
                   "pushl $0\n\t"
                   "leal 8(%ebp),%ecx\n\t"
                   "pushl %ecx\n\t"
                   "pushl %eax\n\t"
                   "call " __ASM_NAME("between_engine") "\n\t"
                   "movl -4(%ebp),%ecx\n\t"
                   "movl %ebp,%esp\n\t"
                   "popl %ebp\n\t"
                   __ASM_CFI(".cfi_def_cfa %esp,4\n\t")
                   __ASM_CFI(".cfi_same_value %ebp\n\t")
                   "popl %edx\n\t"
                   "addl %ecx,%esp\n\t"
                   "jmp *%edx" )

/* twenty words of arguments go along; the function says itself how many are its own */
__ASM_GLOBAL_FUNC( between_invoke,
                   "pushl %ebp\n\t"
                   __ASM_CFI(".cfi_adjust_cfa_offset 4\n\t")
                   __ASM_CFI(".cfi_rel_offset %ebp,0\n\t")
                   "movl %esp,%ebp\n\t"
                   __ASM_CFI(".cfi_def_cfa_register %ebp\n\t")
                   "pushl %esi\n\t"
                   __ASM_CFI(".cfi_rel_offset %esi,-4\n\t")
                   "pushl %edi\n\t"
                   __ASM_CFI(".cfi_rel_offset %edi,-8\n\t")
                   "pushl %ebx\n\t"
                   __ASM_CFI(".cfi_rel_offset %ebx,-12\n\t")
                   "subl $0x5c,%esp\n\t"
                   "movl 16(%ebp),%eax\n\t"     /* call */
                   "movl 8(%eax),%esi\n\t"      /* call->args */
                   "addl $4,%esi\n\t"
                   "leal 4(%esp),%edi\n\t"
                   "movl $20,%ecx\n\t"
                   "cld\n\t"
                   "rep; movsl\n\t"
                   "movl 12(%ebp),%eax\n\t"
                   "movl %eax,(%esp)\n\t"
                   "movl %esp,%ebx\n\t"
                   "call *8(%ebp)\n\t"
                   "movl %esp,%ecx\n\t"
                   "subl %ebx,%ecx\n\t"
                   "movl 16(%ebp),%edx\n\t"
                   "movl %ecx,20(%edx)\n\t"     /* call->taken */
                   "leal -12(%ebp),%esp\n\t"
                   "popl %ebx\n\t"
                   __ASM_CFI(".cfi_same_value %ebx\n\t")
                   "popl %edi\n\t"
                   __ASM_CFI(".cfi_same_value %edi\n\t")
                   "popl %esi\n\t"
                   __ASM_CFI(".cfi_same_value %esi\n\t")
                   "popl %ebp\n\t"
                   __ASM_CFI(".cfi_def_cfa %esp,4\n\t")
                   __ASM_CFI(".cfi_same_value %ebp\n\t")
                   "ret" )

#define BETWEEN_STUB    "movl $between_slot,%eax\n\tjmp " __ASM_NAME("between_common")
#define BETWEEN_POINTER ".long "

#else

C_ASSERT(offsetof(struct call, args) == 16);
C_ASSERT(offsetof(struct call, fl) == 24);
C_ASSERT(offsetof(struct call, stack) == 32);

__ASM_GLOBAL_FUNC( between_common,
                   "stp x29, x30, [sp, #-0x90]!\n\t"
                   __ASM_SEH(".seh_save_fplr_x 0x90\n\t")
                   __ASM_CFI(".cfi_def_cfa_offset 0x90\n\t")
                   __ASM_CFI(".cfi_offset 29, -0x90\n\t")
                   __ASM_CFI(".cfi_offset 30, -0x88\n\t")
                   "mov x29, sp\n\t"
                   __ASM_SEH(".seh_set_fp\n\t")
                   __ASM_SEH(".seh_endprologue\n\t")
                   "stp x0, x1, [sp, #0x10]\n\t"
                   "stp x2, x3, [sp, #0x20]\n\t"
                   "stp x4, x5, [sp, #0x30]\n\t"
                   "stp x6, x7, [sp, #0x40]\n\t"
                   "stp d0, d1, [sp, #0x50]\n\t"
                   "stp d2, d3, [sp, #0x60]\n\t"
                   "stp d4, d5, [sp, #0x70]\n\t"
                   "stp d6, d7, [sp, #0x80]\n\t"
                   "mov w0, w16\n\t"
                   "add x1, sp, #0x10\n\t"
                   "add x2, sp, #0x50\n\t"
                   "add x3, sp, #0x90\n\t"
                   "mov x4, xzr\n\t"
                   "bl " __ASM_NAME("between_engine") "\n\t"
                   __ASM_SEH(".seh_startepilogue\n\t")
                   "ldp x29, x30, [sp], #0x90\n\t"
                   __ASM_SEH(".seh_save_fplr_x 0x90\n\t")
                   __ASM_SEH(".seh_endepilogue\n\t")
                   __ASM_CFI(".cfi_def_cfa_offset 0\n\t")
                   __ASM_CFI(".cfi_restore 29\n\t")
                   __ASM_CFI(".cfi_restore 30\n\t")
                   "ret" )

/* sixteen more arguments than those in registers go along */
__ASM_GLOBAL_FUNC( between_invoke,
                   "stp x29, x30, [sp, #-16]!\n\t"
                   __ASM_SEH(".seh_save_fplr_x 16\n\t")
                   __ASM_CFI(".cfi_def_cfa_offset 16\n\t")
                   __ASM_CFI(".cfi_offset 29, -16\n\t")
                   __ASM_CFI(".cfi_offset 30, -8\n\t")
                   "mov x29, sp\n\t"
                   __ASM_SEH(".seh_set_fp\n\t")
                   __ASM_CFI(".cfi_def_cfa_register 29\n\t")
                   __ASM_SEH(".seh_endprologue\n\t")
                   "sub sp, sp, #0x80\n\t"
                   "mov x9, x0\n\t"
                   "mov x0, x1\n\t"
                   "ldp x10, x11, [x2, #16]\n\t"        /* call->args, call->fl */
                   "ldr x12, [x2, #32]\n\t"             /* call->stack */
                   "mov x13, sp\n\t"
                   "mov w14, #8\n"
                   "1:\tldp x15, x16, [x12], #16\n\t"
                   "stp x15, x16, [x13], #16\n\t"
                   "subs w14, w14, #1\n\t"
                   "b.ne 1b\n\t"
                   "ldp d0, d1, [x11]\n\t"
                   "ldp d2, d3, [x11, #16]\n\t"
                   "ldp d4, d5, [x11, #32]\n\t"
                   "ldp d6, d7, [x11, #48]\n\t"
                   "ldr x1, [x10, #8]\n\t"
                   "ldp x2, x3, [x10, #16]\n\t"
                   "ldp x4, x5, [x10, #32]\n\t"
                   "ldp x6, x7, [x10, #48]\n\t"
                   "blr x9\n\t"
                   __ASM_SEH(".seh_startepilogue\n\t")
                   "mov sp, x29\n\t"
                   __ASM_SEH(".seh_set_fp\n\t")
                   __ASM_CFI(".cfi_def_cfa_register 31\n\t")
                   "ldp x29, x30, [sp], #16\n\t"
                   __ASM_SEH(".seh_save_fplr_x 16\n\t")
                   __ASM_SEH(".seh_endepilogue\n\t")
                   __ASM_CFI(".cfi_def_cfa_offset 0\n\t")
                   __ASM_CFI(".cfi_restore 29\n\t")
                   __ASM_CFI(".cfi_restore 30\n\t")
                   "ret" )

#define BETWEEN_STUB    "mov w16, #between_slot\n\tb " __ASM_NAME("between_common")
#define BETWEEN_POINTER ".quad "

#endif

/* the functions, sixteen bytes each, and the table of them */
asm( ".text\n\t"
     ".balign 16\n"
     "between_stubs:\n\t"
     ".set between_slot, 0\n\t"
     ".rept 512\n\t"
     BETWEEN_STUB "\n\t"
     ".balign 16\n\t"
     ".set between_slot, between_slot + 1\n\t"
     ".endr\n\t"
     ".section .rdata,\"dr\"\n\t"
     ".balign 8\n\t"
     ".globl " __ASM_NAME("between_vtbl") "\n"
     __ASM_NAME("between_vtbl") ":\n\t"
     ".set between_slot, 0\n\t"
     ".rept 512\n\t"
     BETWEEN_POINTER "between_stubs + 16 * between_slot\n\t"
     ".set between_slot, between_slot + 1\n\t"
     ".endr\n\t"
     ".text" );

/* ---- its marshaler ---- */

static inline struct between *impl_from_IMarshal(IMarshal *iface)
{
    return CONTAINING_RECORD(iface, struct between, IMarshal_iface);
}

static HRESULT WINAPI between_marshal_QueryInterface(IMarshal *iface, REFIID iid, void **out)
{
    struct between *between = impl_from_IMarshal(iface);

    if (!between->object)       /* the one that reads */
    {
        *out = IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_IMarshal) ? iface : NULL;
        if (*out)
            IMarshal_AddRef(iface);
        return *out ? S_OK : E_NOINTERFACE;
    }
    return between_query(between, iid, out);
}

static ULONG WINAPI between_marshal_AddRef(IMarshal *iface)
{
    return between_addref(impl_from_IMarshal(iface));
}

static ULONG WINAPI between_marshal_Release(IMarshal *iface)
{
    struct between *between = impl_from_IMarshal(iface);

    return between->object ? between_release(between) : InterlockedDecrement(&between->refs);
}

static HRESULT WINAPI between_marshal_GetUnmarshalClass(IMarshal *iface, REFIID iid, void *pv, DWORD dest_context,
        void *reserved, DWORD flags, CLSID *clsid)
{
    if (dest_context != MSHCTX_INPROC && dest_context != MSHCTX_CROSSCTX)
        return E_NOINTERFACE;
    *clsid = CLSID_between;
    return S_OK;
}

static HRESULT WINAPI between_marshal_GetMarshalSizeMax(IMarshal *iface, REFIID iid, void *pv, DWORD dest_context,
        void *reserved, DWORD flags, DWORD *size)
{
    *size = sizeof(struct marshalled);
    return S_OK;
}

static HRESULT WINAPI between_marshal_MarshalInterface(IMarshal *iface, IStream *stream, REFIID iid, void *pv,
        DWORD dest_context, void *reserved, DWORD flags)
{
    struct between *between = impl_from_IMarshal(iface);
    struct marshalled marshalled = { between, GetCurrentProcessId(), flags };
    HRESULT hr;

    if (dest_context != MSHCTX_INPROC && dest_context != MSHCTX_CROSSCTX)
        return E_NOINTERFACE;
    between_addref(between);
    if (FAILED(hr = IStream_Write(stream, &marshalled, sizeof(marshalled), NULL)))
        between_release(between);
    return hr;
}

static HRESULT read_marshalled(IStream *stream, struct marshalled *marshalled)
{
    ULONG size;

    if (IStream_Read(stream, marshalled, sizeof(*marshalled), &size) != S_OK || size != sizeof(*marshalled))
        return STG_E_READFAULT;
    return marshalled->pid == GetCurrentProcessId() ? S_OK : RPC_E_INVALID_OBJREF;
}

static HRESULT WINAPI between_marshal_UnmarshalInterface(IMarshal *iface, IStream *stream, REFIID iid, void **out)
{
    struct marshalled marshalled;
    HRESULT hr;

    *out = NULL;
    if (FAILED(hr = read_marshalled(stream, &marshalled)))
        return hr;
    if (at_home(marshalled.between))
        hr = IUnknown_QueryInterface(marshalled.between->object, iid, out);
    else
        hr = between_query(marshalled.between, iid, out);
    if (!(marshalled.flags & (MSHLFLAGS_TABLESTRONG | MSHLFLAGS_TABLEWEAK)))
        between_release(marshalled.between);
    return hr;
}

static HRESULT WINAPI between_marshal_ReleaseMarshalData(IMarshal *iface, IStream *stream)
{
    struct marshalled marshalled;
    HRESULT hr;

    if (SUCCEEDED(hr = read_marshalled(stream, &marshalled)))
        between_release(marshalled.between);
    return hr;
}

static HRESULT WINAPI between_marshal_DisconnectObject(IMarshal *iface, DWORD reserved)
{
    return S_OK;
}

static const IMarshalVtbl between_marshal_vtbl =
{
    between_marshal_QueryInterface,
    between_marshal_AddRef,
    between_marshal_Release,
    between_marshal_GetUnmarshalClass,
    between_marshal_GetMarshalSizeMax,
    between_marshal_MarshalInterface,
    between_marshal_UnmarshalInterface,
    between_marshal_ReleaseMarshalData,
    between_marshal_DisconnectObject
};

/* ---- the ways in ---- */

static BOOL is_of_the_runtime(REFIID iid, IUnknown *unk)
{
    IInspectable *inspectable;

    /* the number of a handler or list of some type is computed from a text (version 5); all others belong to objects with a name */
    if (iid->Data3 >> 12 == 5 && (iid->Data4[0] & 0xc0) == 0x80)
        return TRUE;
    if (FAILED(IUnknown_QueryInterface(unk, &IID_IInspectable, (void **)&inspectable)))
        return FALSE;
    IInspectable_Release(inspectable);
    return TRUE;
}

/* the marshaler for an interface of the runtime that has no proxy; called in the apartment of the object */
HRESULT between_get_marshaler(REFIID iid, IUnknown *unk, DWORD dest_context, IMarshal **marshal)
{
    struct apartment *apt = com_get_current_apt();
    struct between *between = NULL, *cursor;
    IUnknown *object, *real = NULL;
    IContextCallback *home = NULL;
    ULONG_PTR token = 0;
    BOOL used = FALSE;
    CLSID clsid;
    HRESULT hr;

    if ((dest_context != MSHCTX_INPROC && dest_context != MSHCTX_CROSSCTX) || !is_of_the_runtime(iid, unk))
        return E_NOINTERFACE;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_IInspectable) && SUCCEEDED(CoGetPSClsid(iid, &clsid)))
        return E_NOINTERFACE;
    if (FAILED(hr = IUnknown_QueryInterface(unk, &IID_IUnknown, (void **)&object)))
        return hr;
    if (FAILED(hr = IUnknown_QueryInterface(unk, iid, (void **)&real)))
        goto done;
    if (apt && !apt->multi_threaded && (FAILED(hr = apartment_createwindowifneeded(apt))
            || FAILED(hr = CoGetObjectContext(&IID_IContextCallback, (void **)&home)) || FAILED(hr = CoGetContextToken(&token))))
        goto done;

    EnterCriticalSection(&between_cs);
    LIST_FOR_EACH_ENTRY(cursor, &between_objects, struct between, entry)
        if (cursor->object == object && cursor->token == token)
        {
            between = cursor;
            between_addref(between);
            break;
        }
    if (!between && (between = calloc(1, sizeof(*between))))
    {
        between->IMarshal_iface.lpVtbl = &between_marshal_vtbl;
        between->refs = 1;
        between->object = object;
        between->home = home;
        between->token = token;
        between->unknown.vtbl = between_vtbl;
        between->unknown.whole = between;
        between->unknown.iid = IID_IUnknown;
        between->unknown.real = object;
        list_add_head(&between_objects, &between->entry);
        object = NULL;
        home = NULL;
    }
    if (between && !IsEqualIID(iid, &IID_IUnknown))
        face_add(between, iid, real, &used);
    LeaveCriticalSection(&between_cs);

    hr = between ? S_OK : E_OUTOFMEMORY;
    if (between)
        *marshal = &between->IMarshal_iface;
done:
    if (home)
        IContextCallback_Release(home);
    if (real && !used)
        IUnknown_Release(real);
    if (object)
        IUnknown_Release(object);
    return hr;
}

/* the one for what lies in a stream; S_FALSE = it is not for him */
HRESULT between_get_unmarshaler(REFCLSID clsid, IMarshal **marshal)
{
    static struct between reader = { { &between_marshal_vtbl }, 1 };

    if (!IsEqualCLSID(clsid, &CLSID_between))
        return S_FALSE;
    *marshal = &reader.IMarshal_iface;
    IMarshal_AddRef(*marshal);
    return S_OK;
}

#else  /* ARM64EC: the calls of x86-64 programs come in another way */

HRESULT between_get_marshaler(REFIID iid, IUnknown *unk, DWORD dest_context, IMarshal **marshal)
{
    return E_NOINTERFACE;
}

HRESULT between_get_unmarshaler(REFCLSID clsid, IMarshal **marshal)
{
    return S_FALSE;
}

#endif
