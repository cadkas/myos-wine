/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
/* knowndlls.h - the libraries every program gets from the system directory, whatever lies beside it (\KnownDlls).
 * Windows' KnownDLLs key, the libraries those depend on, and the MyOS backends (a foreign win32u or freetype can never
 * work here).  Used by ntdll (NtOpenSection).  A program with next to no rights can load none of them, as on Windows. */
#ifndef MYOS_KNOWNDLLS_H
#define MYOS_KNOWNDLLS_H

static const char *const myos_known_dlls[] = {
    "advapi32.dll", "bcrypt.dll", "bcryptprimitives.dll", "cfgmgr32.dll", "clbcatq.dll", "combase.dll",
    "comdlg32.dll", "coml2.dll", "crypt32.dll", "difxapi.dll", "gdi32.dll", "gdi32full.dll", "gdiplus.dll",
    "imagehlp.dll", "imm32.dll", "kernel32.dll", "kernelbase.dll", "msasn1.dll", "msctf.dll", "msvcrt.dll",
    "msvcp_win.dll", "normaliz.dll", "nsi.dll", "ntdll.dll", "ole32.dll", "oleaut32.dll", "psapi.dll",
    "rpcrt4.dll", "sechost.dll", "setupapi.dll", "shcore.dll", "shell32.dll", "shlwapi.dll", "ucrtbase.dll",
    "user32.dll", "win32u.dll", "wintrust.dll", "wldap32.dll", "wow64.dll", "wow64cpu.dll", "wow64win.dll",
    "ws2_32.dll", "xtajit.dll", "xtajit64.dll",
    /* MyOS backends */
    "win32u_myos.dll", "freetype.dll", "myos_wine.dll", "winemyos.drv", "myos.dll",
};

/* upper and lower case are the same */
static inline int myos_is_known_dll(const char *name)
{
    for (unsigned int k = 0; k < sizeof(myos_known_dlls) / sizeof(myos_known_dlls[0]); k++) {
        const char *a = name, *b = myos_known_dlls[k];
        while (*a && *b && ((*a >= 'A' && *a <= 'Z') ? *a + 32 : *a) == *b) { a++; b++; }
        if (!*a && !*b) return 1;
    }
    return 0;
}
#endif
