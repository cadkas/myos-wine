#!/usr/bin/env python3
# Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
"""build/win32u_stubs.py WIN32U.DLL... - the calls of win32u.dll take the short way.

The stubs of Wine's win32u.dll look like Windows' (mov r10,rcx; mov eax,N; testb $1,0x7ffe0308; jne 1f; syscall; ret; 1: call *0x7ffe1000), and the
"syscall" goes to the kernel, which sends the program on to the function in win32u_myos.dll - code of the same process.  Here the two addresses
in each stub are exchanged: when the byte at 0x7ffe1060 is 1 the stub jumps through 0x7ffe1008 straight to ntdll's myos_win32u_direct
(wine/ntdll_myos/ntdll_myos_wine_shim.c; the kernel sets both, kernel/pe_loader.c).  A kernel that does not know them leaves the byte 0: the old way.
The look of a stub (number, syscall, length) stays.  Run by the wine Makefile; a file that is changed already is left alone.  x86-64 only."""
import sys

OLD = bytes.fromhex('f604250803fe7f0175030f05c3eb01c3ff14250010fe7fc3')
NEW = bytes.fromhex('f604256010fe7f0175030f05c3eb01c3ff24250810fe7fc3')

for name in sys.argv[1:]:
    data = open(name, 'rb').read()
    old, new = data.count(OLD), data.count(NEW)
    if old:
        open(name, 'wb').write(data.replace(OLD, NEW))
        print('%s: %d calls take the short way now' % (name, old))
    elif not new:
        sys.exit('%s: no stubs found - has winebuild changed their form?' % name)
