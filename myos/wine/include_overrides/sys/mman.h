/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* sys/mman.h - POSIX mmap stubs for Wine on MyOS */
#ifndef _SYS_MMAN_H
#define _SYS_MMAN_H

#include <stddef.h>

#define PROT_READ   0x1
#define PROT_WRITE  0x2
#define PROT_EXEC   0x4
#define MAP_PRIVATE 0x02
#define MAP_SHARED  0x01
#define MAP_ANONYMOUS 0x20
#define MAP_FAILED  ((void*)-1)

#define MS_ASYNC      0x1
#define MS_INVALIDATE 0x2
#define MS_SYNC       0x4

#define MREMAP_MAYMOVE 0x1
#define MREMAP_FIXED   0x2

/* Real implementations in the MyOS POSIX facade using MyOS syscalls */
void *mmap(void *addr, size_t len, int prot, int flags, int fd, long off);
int munmap(void *addr, size_t len);
int msync(void *addr, size_t len, int flags);
void *mremap(void *old_address, size_t old_size, size_t new_size, int flags, ...);

#endif
