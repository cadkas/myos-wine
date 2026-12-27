/*
 * pnputil.exe - Plug and Play driver package utility for MyOS / Wine
 *
 * Supports both legacy (-a, -i, -d, -e, -f) and Windows 10/11 (/add-driver,
 * /install, /subdirs, /delete-driver, /uninstall, /force, /enum-drivers)
 * flags, routing driver installation through newdev.dll!DiInstallDriverW and
 * setupapi.dll!SetupCopyOEMInfW.
 */

#include <stdio.h>
#include <wchar.h>
#include <windows.h>
#include <setupapi.h>
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(pnputil);

typedef BOOL (WINAPI *pfn_DiInstallDriverW)(HWND, LPCWSTR, DWORD, PBOOL);
typedef BOOL (WINAPI *pfn_DiUninstallDriverW)(HWND, LPCWSTR, DWORD, PBOOL);
typedef BOOL (WINAPI *pfn_SetupCopyOEMInfW)(PCWSTR, PCWSTR, DWORD, DWORD, PWSTR, DWORD, PDWORD, PWSTR *);
typedef BOOL (WINAPI *pfn_SetupUninstallOEMInfW)(PCWSTR, DWORD, PVOID);

static pfn_DiInstallDriverW     pDiInstallDriverW;
static pfn_DiUninstallDriverW   pDiUninstallDriverW;
static pfn_SetupCopyOEMInfW     pSetupCopyOEMInfW;
static pfn_SetupUninstallOEMInfW pSetupUninstallOEMInfW;

static int g_added = 0, g_failed = 0;

static BOOL is_opt(const WCHAR *arg, const WCHAR *a, const WCHAR *b)
{
    if (!arg || (arg[0] != L'-' && arg[0] != L'/')) return FALSE;
    if (a && !_wcsicmp(arg + 1, a)) return TRUE;
    if (b && !_wcsicmp(arg + 1, b)) return TRUE;
    return FALSE;
}

static void init_apis(void)
{
    HMODULE hnew = LoadLibraryW(L"newdev.dll");
    HMODULE hset = LoadLibraryW(L"setupapi.dll");
    if (hnew)
    {
        pDiInstallDriverW = (pfn_DiInstallDriverW)GetProcAddress(hnew, "DiInstallDriverW");
        pDiUninstallDriverW = (pfn_DiUninstallDriverW)GetProcAddress(hnew, "DiUninstallDriverW");
    }
    if (hset)
    {
        pSetupCopyOEMInfW = (pfn_SetupCopyOEMInfW)GetProcAddress(hset, "SetupCopyOEMInfW");
        pSetupUninstallOEMInfW = (pfn_SetupUninstallOEMInfW)GetProcAddress(hset, "SetupUninstallOEMInfW");
    }
}

static void process_inf(const WCHAR *inf_path, BOOL do_install)
{
    WCHAR full[MAX_PATH] = { 0 };
    WCHAR oem[MAX_PATH] = { 0 };
    BOOL reboot = FALSE;
    BOOL ok = FALSE;

    if (!GetFullPathNameW(inf_path, ARRAY_SIZE(full), full, NULL))
        lstrcpynW(full, inf_path, ARRAY_SIZE(full));

    wprintf(L"Adding driver package: %ls\n", full);

    if (do_install && pDiInstallDriverW)
    {
        ok = pDiInstallDriverW(NULL, full, 0, &reboot);
    }
    else if (pSetupCopyOEMInfW)
    {
        ok = pSetupCopyOEMInfW(full, NULL, SPOST_NONE, 0, oem, ARRAY_SIZE(oem), NULL, NULL);
    }

    if (ok)
    {
        wprintf(L"Driver package added successfully.%ls\n", reboot ? L" (Restart required)" : L"");
        g_added++;
    }
    else
    {
        DWORD err = GetLastError();
        wprintf(L"Failed to add driver package %ls (error %lu).\n", full, err);
        WINE_WARN("Failed to process %s: err=%lu\n", wine_dbgstr_w(full), err);
        g_failed++;
    }
}

static void scan_infs(const WCHAR *dir, const WCHAR *pattern, BOOL subdirs, BOOL do_install)
{
    WCHAR search[MAX_PATH], path[MAX_PATH];
    WIN32_FIND_DATAW fd;
    HANDLE h;

    swprintf(search, ARRAY_SIZE(search), L"%ls\\%ls", dir, pattern);
    h = FindFirstFileW(search, &fd);
    if (h != INVALID_HANDLE_VALUE)
    {
        do
        {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            swprintf(path, ARRAY_SIZE(path), L"%ls\\%ls", dir, fd.cFileName);
            process_inf(path, do_install);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }

    if (subdirs)
    {
        swprintf(search, ARRAY_SIZE(search), L"%ls\\*", dir);
        h = FindFirstFileW(search, &fd);
        if (h != INVALID_HANDLE_VALUE)
        {
            do
            {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
                swprintf(path, ARRAY_SIZE(path), L"%ls\\%ls", dir, fd.cFileName);
                scan_infs(path, pattern, TRUE, do_install);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
}

static int add_drivers(const WCHAR *spec, BOOL subdirs, BOOL do_install)
{
    WCHAR full[MAX_PATH] = { 0 };
    WCHAR dir[MAX_PATH] = { 0 };
    const WCHAR *pat = NULL;
    WCHAR *slash;

    if (!GetFullPathNameW(spec, ARRAY_SIZE(full), full, NULL))
        lstrcpynW(full, spec, ARRAY_SIZE(full));

    if (!wcschr(full, L'*') && !wcschr(full, L'?') && !subdirs)
    {
        DWORD attr = GetFileAttributesW(full);
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY))
        {
            scan_infs(full, L"*.inf", FALSE, do_install);
        }
        else
        {
            process_inf(full, do_install);
        }
    }
    else
    {
        lstrcpynW(dir, full, ARRAY_SIZE(dir));
        slash = wcsrchr(dir, L'\\');
        if (slash)
        {
            *slash = 0;
            pat = slash + 1;
        }
        else
        {
            GetCurrentDirectoryW(ARRAY_SIZE(dir), dir);
            pat = full;
        }
        if (!pat || !*pat) pat = L"*.inf";
        scan_infs(dir, pat, subdirs, do_install);
    }

    wprintf(L"Total driver packages: %d\nAdded driver packages: %d\n", g_added + g_failed, g_added);
    return (g_added > 0 || g_failed == 0) ? 0 : 1;
}

static int delete_driver(const WCHAR *oem_inf, BOOL force, BOOL uninstall)
{
    WCHAR full[MAX_PATH];
    BOOL reboot = FALSE;
    BOOL ok = FALSE;

    if (wcschr(oem_inf, L'\\') || wcschr(oem_inf, L':'))
        lstrcpynW(full, oem_inf, ARRAY_SIZE(full));
    else
    {
        WCHAR win[MAX_PATH];
        GetWindowsDirectoryW(win, ARRAY_SIZE(win));
        swprintf(full, ARRAY_SIZE(full), L"%ls\\INF\\%ls", win, oem_inf);
    }

    if ((uninstall || force) && pDiUninstallDriverW)
        ok = pDiUninstallDriverW(NULL, full, 0, &reboot);
    else if (pSetupUninstallOEMInfW)
        ok = pSetupUninstallOEMInfW(oem_inf, force ? 1 : 0, NULL);

    if (ok)
    {
        wprintf(L"Driver package deleted successfully.\n");
        return 0;
    }
    wprintf(L"Failed to delete driver package %ls (error %lu).\n", oem_inf, GetLastError());
    return 1;
}

static int enum_drivers(void)
{
    WCHAR win[MAX_PATH], pat[MAX_PATH];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    int count = 0;

    GetWindowsDirectoryW(win, ARRAY_SIZE(win));
    swprintf(pat, ARRAY_SIZE(pat), L"%ls\\INF\\oem*.inf", win);
    h = FindFirstFileW(pat, &fd);
    if (h != INVALID_HANDLE_VALUE)
    {
        do
        {
            wprintf(L"Published Name: %ls\n\n", fd.cFileName);
            count++;
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (!count) wprintf(L"No third-party driver packages found.\n");
    return 0;
}

int __cdecl wmain(int argc, WCHAR *argv[])
{
    BOOL do_add = FALSE, do_install = FALSE, do_subdirs = FALSE;
    BOOL do_delete = FALSE, do_force = FALSE, do_uninstall = FALSE, do_enum = FALSE;
    const WCHAR *target = NULL;
    int i;

    if (argc < 2)
    {
        wprintf(L"Microsoft PnP Utility (MyOS)\n"
                L"Usage:\n"
                L"  pnputil /add-driver <filename.inf | wildcard> [/subdirs] [/install]\n"
                L"  pnputil -i -a <filename.inf>\n"
                L"  pnputil /delete-driver <oem#.inf> [/uninstall] [/force]\n"
                L"  pnputil /enum-drivers\n");
        return 0;
    }

    for (i = 1; i < argc; i++)
    {
        if (is_opt(argv[i], L"?", L"help") || is_opt(argv[i], L"h", NULL))
        {
            wprintf(L"pnputil /add-driver <inf> [/subdirs] [/install] | /delete-driver <oem.inf> | /enum-drivers\n");
            return 0;
        }
        else if (is_opt(argv[i], L"a", L"add-driver"))
        {
            do_add = TRUE;
            if (i + 1 < argc && argv[i + 1][0] != L'-' && argv[i + 1][0] != L'/')
                target = argv[++i];
        }
        else if (is_opt(argv[i], L"i", L"install"))
        {
            do_install = TRUE;
        }
        else if (is_opt(argv[i], L"subdirs", NULL))
        {
            do_subdirs = TRUE;
        }
        else if (is_opt(argv[i], L"d", L"delete-driver"))
        {
            do_delete = TRUE;
            if (i + 1 < argc && argv[i + 1][0] != L'-' && argv[i + 1][0] != L'/')
                target = argv[++i];
        }
        else if (is_opt(argv[i], L"f", L"force"))
        {
            do_force = TRUE;
        }
        else if (is_opt(argv[i], L"uninstall", NULL))
        {
            do_uninstall = TRUE;
        }
        else if (is_opt(argv[i], L"e", L"enum-drivers"))
        {
            do_enum = TRUE;
        }
        else if (is_opt(argv[i], L"reboot", NULL))
        {
            /* accepted */
        }
        else if (!target && argv[i][0] != L'-' && argv[i][0] != L'/')
        {
            target = argv[i];
        }
    }

    init_apis();

    if (do_add && target)
        return add_drivers(target, do_subdirs, do_install);
    if (do_delete && target)
        return delete_driver(target, do_force, do_uninstall);
    if (do_enum)
        return enum_drivers();

    WINE_FIXME("unhandled pnputil args (argc=%d)\n", argc);
    return 0;
}
