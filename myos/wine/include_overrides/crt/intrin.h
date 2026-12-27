/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* Minimal intrin.h — compiler intrinsics for Wine ntdll */
#ifndef _WINE_CRT_INTRIN_H
#define _WINE_CRT_INTRIN_H

/* Bit scanning intrinsics — winnt.h already provides these via BitScanForward
 * macros, so we just provide the __lzcnt and __popcnt variants here. */

/* Byte swap */
static __inline__ unsigned short _byteswap_ushort(unsigned short val) {
    return __builtin_bswap16(val);
}
static __inline__ unsigned long _byteswap_ulong(unsigned long val) {
    return __builtin_bswap32(val);
}
static __inline__ unsigned long long _byteswap_uint64(unsigned long long val) {
    return __builtin_bswap64(val);
}

/* Rotation */
static __inline__ unsigned int _rotl(unsigned int val, int shift) {
    return (val << shift) | (val >> (32 - shift));
}
static __inline__ unsigned int _rotr(unsigned int val, int shift) {
    return (val >> shift) | (val << (32 - shift));
}

/* Memory barriers */
#define _ReadWriteBarrier() __asm__ __volatile__("" ::: "memory")
#define _ReadBarrier()      _ReadWriteBarrier()
#define _WriteBarrier()     _ReadWriteBarrier()
/* Note: MemoryBarrier is defined as a function in winnt.h — do not redefine as macro */

/* Interlocked operations — winnt.h already provides these via macros.
 * Only provide if winnt.h hasn't been included yet. */

/* Pause instruction for spin loops */
static __inline__ void _mm_pause(void) {
#if defined(__aarch64__) || defined(__arm64ec__)
    __asm__ __volatile__("yield");
#else
    __asm__ __volatile__("pause");
#endif
}
/* Note: YieldProcessor is defined as a function in winnt.h — do not redefine as macro */

/* CPUID */
static __inline__ void __cpuid(int info[4], int leaf) {
#if defined(__aarch64__) || defined(__arm64ec__)
    (void)leaf; info[0] = info[1] = info[2] = info[3] = 0;   /* no CPUID on ARM64 */
#else
    __asm__ __volatile__("cpuid" : "=a"(info[0]), "=b"(info[1]), "=c"(info[2]), "=d"(info[3]) : "a"(leaf), "c"(0));
#endif
}

#endif /* _WINE_CRT_INTRIN_H */
