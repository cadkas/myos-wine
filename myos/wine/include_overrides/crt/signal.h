/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* Minimal signal.h for compiling Wine ntdll PE sources. */
#ifndef _WINE_CRT_SIGNAL_H
#define _WINE_CRT_SIGNAL_H

#define SIGINT    2
#define SIGILL    4
#define SIGFPE    8
#define SIGSEGV  11
#define SIGTERM  15
#define SIGABRT  22

typedef void (*__sighandler_t)(int);

__sighandler_t signal(int sig, __sighandler_t handler);
int raise(int sig);

#define SIG_DFL ((__sighandler_t)0)
#define SIG_IGN ((__sighandler_t)1)
#define SIG_ERR ((__sighandler_t)-1)

#endif /* _WINE_CRT_SIGNAL_H */
