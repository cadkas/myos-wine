/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
/* myos_fastmem.h - memcpy/memmove/memset/memcmp for the MyOS Wine-side DLLs that bring their own
 * minimal CRT (win32u_myos crt_support.c, freetype_wine_crt.c, myospdf wineps_pdf.c).
 *
 * Byte loops there took 90 % of a GL program's CPU time in a full-screen present (kernel profiler,
 * 2026-11-19): every GDI blit/fill, window surface flush and glyph copy of every Wine program goes
 * through these.  x86-64: the bulk as 8-byte movsq/stosq with byte head/tail - QEMU's TCG executes
 * rep movsb/stosb one byte per iteration (userland/freestanding_libc.c learned that), real CPUs run
 * both at full speed.  Elsewhere (ARM64, ARM64EC, i386) eight bytes at a time in C.  Tails go
 * through volatile pointers so the compiler cannot turn a loop back into a call of the function it
 * sits in.  Checked against glibc with random sizes and close overlaps in both directions.
 *
 * Use: #include this, then
 *   void *memcpy(void *d, const void *s, size_t n) { return myos_fast_memmove(d, s, n); }   etc. */
#ifndef MYOS_FASTMEM_H
#define MYOS_FASTMEM_H

#include <stddef.h>
#include <stdint.h>

typedef uint64_t __attribute__((aligned(1), may_alias)) myos_fm_u64;

#if defined(__x86_64__) && !defined(__arm64ec__)
#define MYOS_FM_X86 1
#else
#define MYOS_FM_X86 0
#endif

/* forward: correct for separate ranges and for an overlap with d below s (each 8-byte unit is read
 * before it is written, later reads lie above every earlier write) */
static inline void myos_fm_fwd(unsigned char *d, const unsigned char *s, size_t n)
{
#if MYOS_FM_X86
    if (n >= 32)
    {
        size_t head = (0 - (uintptr_t)d) & 7, q;
        n -= head;
        if (head) __asm__ __volatile__( "rep movsb" : "+D"(d), "+S"(s), "+c"(head) : : "memory" );
        q = n >> 3;
        n &= 7;
        __asm__ __volatile__( "rep movsq" : "+D"(d), "+S"(s), "+c"(q) : : "memory" );
    }
    if (n) __asm__ __volatile__( "rep movsb" : "+D"(d), "+S"(s), "+c"(n) : : "memory" );
#else
    volatile unsigned char *vd;
    const volatile unsigned char *vs;
    while (n >= 32)          /* all four loads before the stores */
    {
        uint64_t a = *(const myos_fm_u64 *)(s), b = *(const myos_fm_u64 *)(s + 8);
        uint64_t e = *(const myos_fm_u64 *)(s + 16), f = *(const myos_fm_u64 *)(s + 24);
        *(myos_fm_u64 *)(d) = a; *(myos_fm_u64 *)(d + 8) = b;
        *(myos_fm_u64 *)(d + 16) = e; *(myos_fm_u64 *)(d + 24) = f;
        d += 32; s += 32; n -= 32;
    }
    while (n >= 8) { uint64_t a = *(const myos_fm_u64 *)s; *(myos_fm_u64 *)d = a; d += 8; s += 8; n -= 8; }
    vd = d; vs = s;
    while (n--) *vd++ = *vs++;
#endif
}

/* d above s, overlapping: highest bytes first */
static inline void myos_fm_bwd(unsigned char *d, const unsigned char *s, size_t n)
{
    volatile unsigned char *vd = d;
    const volatile unsigned char *vs = s;
    size_t r = n & 7, off = n;
    while (off >= r + 8)
    {
        uint64_t a;
        off -= 8;
        a = *(const myos_fm_u64 *)(s + off);
        *(myos_fm_u64 *)(d + off) = a;
    }
    while (r--) vd[r] = vs[r];
}

static inline void *myos_fast_memmove(void *dst, const void *src, size_t n)
{
    if ((size_t)((unsigned char *)dst - (const unsigned char *)src) >= n)
        myos_fm_fwd((unsigned char *)dst, (const unsigned char *)src, n);
    else
        myos_fm_bwd((unsigned char *)dst, (const unsigned char *)src, n);
    return dst;
}

static inline void *myos_fast_memset(void *dst, int c, size_t n)
{
#if MYOS_FM_X86
    void *d = dst;
    if (n >= 32)
    {
        uint64_t v8 = (uint64_t)(unsigned char)c * 0x0101010101010101ULL;
        size_t head = (0 - (uintptr_t)d) & 7, q;
        n -= head;
        if (head) __asm__ __volatile__( "rep stosb" : "+D"(d), "+c"(head) : "a"(c) : "memory" );
        q = n >> 3;
        n &= 7;
        __asm__ __volatile__( "rep stosq" : "+D"(d), "+c"(q) : "a"(v8) : "memory" );
    }
    if (n) __asm__ __volatile__( "rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory" );
#else
    unsigned char *d = (unsigned char *)dst;
    volatile unsigned char *vd;
    uint64_t v = (unsigned char)c;
    v |= v << 8; v |= v << 16; v |= v << 32;
    while (n >= 32)
    {
        *(myos_fm_u64 *)(d) = v; *(myos_fm_u64 *)(d + 8) = v;
        *(myos_fm_u64 *)(d + 16) = v; *(myos_fm_u64 *)(d + 24) = v;
        d += 32; n -= 32;
    }
    while (n >= 8) { *(myos_fm_u64 *)d = v; d += 8; n -= 8; }
    vd = d;
    while (n--) *vd++ = (unsigned char)c;
#endif
    return dst;
}

static inline int myos_fast_memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *p = (const unsigned char *)a;
    const unsigned char *q = (const unsigned char *)b;
    while (n >= 8 && *(const myos_fm_u64 *)p == *(const myos_fm_u64 *)q) { p += 8; q += 8; n -= 8; }
    while (n--)
    {
        if (*p != *q) return (int)*p - (int)*q;
        p++; q++;
    }
    return 0;
}

#endif
