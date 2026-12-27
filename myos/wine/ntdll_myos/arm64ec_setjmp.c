/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* setjmp / longjmp for the try blocks of an ARM64EC ntdll (wine/Makefile ARCH=arm64ec).
 *
 * ntdll's own _setjmpex (signal_arm64ec.c) unwinds one frame to learn whether the caller is
 * x86-64 code; the unwinder looks up module data with RtlImageNtHeader, whose try block would
 * call setjmp again - without end.  The try blocks of the MyOS build (include_overrides/
 * wine/exception.h) and the backend's own jump buffers therefore use this self-contained pair:
 * the callee-saved ARM64EC registers in the x86-64 jump buffer layout, as Wine's winecrt0 does
 * for its __wine_setjmpex.  (After libs/winecrt0/setjmp.c; the SIMD pairs are stored and
 * loaded at the same offsets here.) */
#ifdef __arm64ec__

int __attribute__((naked)) myos_ec_setjmpex(void *buf, void *frame)
{
    __asm__("stp x29, x30, [sp, #-16]!\n\t"
            "stp x1, x27,  [x0]\n\t"          /* Frame, Rbx */
            "add x1, sp, #16\n\t"
            "stp x1, x29,  [x0, #0x10]\n\t"   /* Rsp, Rbp */
            "mov x29, sp\n\t"
            "stp x25, x26, [x0, #0x20]\n\t"   /* Rsi, Rdi */
            "stp x19, x20, [x0, #0x30]\n\t"   /* R12, R13 */
            "stp x21, x22, [x0, #0x40]\n\t"   /* R14, R15 */
            "str x30,      [x0, #0x50]\n\t"   /* Rip */
            "stp d8,  d9,  [x0, #0x80]\n\t"
            "stp d10, d11, [x0, #0x90]\n\t"
            "stp d12, d13, [x0, #0xa0]\n\t"
            "stp d14, d15, [x0, #0xb0]\n\t"
            "mov x0, #0\n\t"
            "ldp x29, x30, [sp], #16\n\t"
            "ret");
}

void __attribute__((naked, noreturn)) myos_ec_longjmp(void *buf, int retval)
{
    __asm__("mov x2, x0\n\t"
            "mov w0, w1\n\t"
            "ldr x27,      [x2, #0x08]\n\t"
            "ldp x3,  x29, [x2, #0x10]\n\t"
            "ldp x25, x26, [x2, #0x20]\n\t"
            "ldp x19, x20, [x2, #0x30]\n\t"
            "ldp x21, x22, [x2, #0x40]\n\t"
            "ldr x30,      [x2, #0x50]\n\t"
            "ldp d8,  d9,  [x2, #0x80]\n\t"
            "ldp d10, d11, [x2, #0x90]\n\t"
            "ldp d12, d13, [x2, #0xa0]\n\t"
            "ldp d14, d15, [x2, #0xb0]\n\t"
            "mov sp, x3\n\t"
            "ret");
}

#endif
