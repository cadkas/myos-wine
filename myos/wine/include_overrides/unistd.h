/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* unistd.h - POSIX stubs for Wine on MyOS */
#ifndef _UNISTD_H
#define _UNISTD_H

#include <stddef.h>
#include <sys/types.h>

/* Real implementations in win32u_stubs.c using MyOS syscalls */
int close(int fd);
ssize_t read(int fd, void *buf, size_t n);
ssize_t write(int fd, const void *buf, size_t n);
off_t lseek(int fd, off_t off, int whence);
int access(const char *path, int mode);
int unlink(const char *path);

#define F_OK 0
#define R_OK 4
#define W_OK 2
#define X_OK 1

#endif
