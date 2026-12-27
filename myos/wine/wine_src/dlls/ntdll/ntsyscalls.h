/* ntsyscalls.h — Neutralized for MyOS
 *
 * Original Wine version (saved as ntsyscalls.h.orig) defines ALL_SYSCALLS
 * as a list of SYSCALL_ENTRY(id, name, args) for every Nt* function.
 * In signal_x86_64.c that expands to __ASM_SYSCALL_FUNC(id, name) which
 * generates pure-asm stubs:  mov r10,rcx; mov eax,id; syscall; ret
 *
 * On MyOS those stubs are wrong: our syscall numbers don't match Windows',
 * and they shadow our proper C implementations in ntdll_myos/ at link time
 * (Wine PE objects are listed first on the link line, and LDFLAGS uses
 * --allow-multiple-definition, so the asm stubs win).
 *
 * Empty ALL_SYSCALLS / ALL_SYSCALLS32 here means signal_x86_64.c emits no
 * conflicting stubs, and the C implementations from ntdll_myos take effect.
 *
 * NOTE: include_overrides/ntsyscalls.h is unreachable from signal_x86_64.c
 * because GCC's #include "..." rule searches the source file's directory
 * first, which is this same directory. That's why we patch the real file.
 */
#ifndef __WINE_NTSYSCALLS_H
#define __WINE_NTSYSCALLS_H

#define ALL_SYSCALLS32
#define ALL_SYSCALLS

#endif /* __WINE_NTSYSCALLS_H */
