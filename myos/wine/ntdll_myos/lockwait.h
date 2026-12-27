/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* lockwait.h: one round of waiting for a lock that is held only for an instant.  Its owner may be off the processor - its time was up, or it stands behind a thread of higher priority -,
 * so whoever waits looks for a moment, then gives the processor away, then sleeps.  Without the last two, four threads of a browser kept all four processors of a virtual machine busy
 * with a lock whose owner never got one (2026-12-27). */
#ifndef MYOS_LOCKWAIT_H
#define MYOS_LOCKWAIT_H

extern void myos_task_yield(void);
extern int myos_timer_usleep(unsigned long long us);

static inline void myos_lock_round(unsigned int *rounds)
{
    if (++*rounds <= 64) {
#if defined(__aarch64__) || defined(__arm64ec__)
        __asm__ __volatile__("yield");
#else
        __asm__ __volatile__("pause");
#endif
    } else if (*rounds <= 192) myos_task_yield();
    else myos_timer_usleep(500);
}

#endif
