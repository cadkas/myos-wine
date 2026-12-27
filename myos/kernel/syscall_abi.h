/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
#ifndef MYOS_SYSCALL_ABI_H
#define MYOS_SYSCALL_ABI_H

#include <stdint.h>

/* Disjoint wire namespace for native MyOS syscalls.
 *
 * Internal MyOS syscall indices remain dense (0 .. SYSCALL_MAX-1) in
 * kernel/syscall_list.h so dispatch tables, nolock bitmaps, profilers and
 * diagnostics stay compact. On the user/kernel syscall ABI (x86_64 SYSCALL
 * EAX and AArch64 SVC X16), every native MyOS syscall carries this 20-bit
 * tag in bits 12..31 so MyOS syscalls never overlap Windows NT service IDs
 * (0x0000..0x1FFF, where KiSystemCall64 ignores bits 13..31). */
#define MYOS_SYSCALL_TAG        0x4D595000u
#define MYOS_SYSCALL_TAG_MASK   0xFFFFF000u
#define MYOS_SYSCALL_NR_MASK    0x00000FFFu

#define MYOS_SYSCALL_ENCODE(nr) \
    (MYOS_SYSCALL_TAG | ((uint32_t)(nr) & MYOS_SYSCALL_NR_MASK))

#define MYOS_SYSCALL_IS_NATIVE(raw) \
    (((uint32_t)(raw) & MYOS_SYSCALL_TAG_MASK) == MYOS_SYSCALL_TAG)

#define MYOS_SYSCALL_DECODE(raw) \
    ((uint32_t)(raw) & MYOS_SYSCALL_NR_MASK)

#endif /* MYOS_SYSCALL_ABI_H */
