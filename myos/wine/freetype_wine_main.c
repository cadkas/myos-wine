/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com */
/*
 * freetype_wine_main.c - DllMain for Wine-compatible FreeType DLL
 *
 * This DLL exports the standard FreeType 2 API (FT_Init_FreeType, etc.)
 * for use by Wine's win32u freetype.c module via dlopen/dlsym.
 */

int __attribute__((stdcall)) DllMain(void *hinstDLL, unsigned long fdwReason, void *lpvReserved)
{
    (void)hinstDLL; (void)fdwReason; (void)lpvReserved;
    return 1;
}
