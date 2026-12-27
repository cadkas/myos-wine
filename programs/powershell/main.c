/*
 * Copyright 2017 Jactry Zeng for CodeWeavers
 * MyOS: minimal PowerShell command shim for SFX driver installers (delegates to pwsh.exe if installed,
 *       otherwise supports SHA-256 BigInteger package integrity verification + Start-Process).
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "windef.h"
#include "winbase.h"
#include "bcrypt.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(powershell);

/* Add 32-byte big-endian unsigned SHA-256 hash into 64-byte little-endian limb accumulator (16 x uint32) */
static void big_add_be256(DWORD acc[16], const BYTE h[32])
{
    ULONGLONG carry = 0;
    int i;
    for (i = 0; i < 8; i++)
    {
        int off = (7 - i) * 4;
        DWORD word = ((DWORD)h[off] << 24) | ((DWORD)h[off + 1] << 16) |
                     ((DWORD)h[off + 2] << 8) | (DWORD)h[off + 3];
        ULONGLONG sum = (ULONGLONG)acc[i] + (ULONGLONG)word + carry;
        acc[i] = (DWORD)sum;
        carry = sum >> 32;
    }
    for (i = 8; i < 16 && carry; i++)
    {
        ULONGLONG sum = (ULONGLONG)acc[i] + carry;
        acc[i] = (DWORD)sum;
        carry = sum >> 32;
    }
}

static void big_to_dec(const DWORD acc_in[16], WCHAR *out, size_t cap)
{
    DWORD tmp[16];
    WCHAR rev[200];
    int n = 0, i;
    memcpy(tmp, acc_in, sizeof(tmp));
    for (;;)
    {
        int nonzero = 0;
        ULONGLONG rem = 0;
        for (i = 15; i >= 0; i--)
        {
            ULONGLONG cur = (rem << 32) | tmp[i];
            tmp[i] = (DWORD)(cur / 10);
            rem = cur % 10;
            if (tmp[i]) nonzero = 1;
        }
        if (n < (int)ARRAY_SIZE(rev) - 1) rev[n++] = (WCHAR)(L'0' + rem);
        if (!nonzero) break;
    }
    if (n == 0) rev[n++] = L'0';
    for (i = 0; i < n && (size_t)i + 1 < cap; i++) out[i] = rev[n - 1 - i];
    out[i] = 0;
}

static BOOL hash_file_sha256(BCRYPT_ALG_HANDLE alg, const WCHAR *path, BYTE out[32])
{
    HANDLE f;
    BCRYPT_HASH_HANDLE h = NULL;
    BYTE buf[65536];
    DWORD rd;
    BOOL ok = FALSE;

    f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (f == INVALID_HANDLE_VALUE) return FALSE;
    if (BCryptCreateHash(alg, &h, NULL, 0, NULL, 0, 0) == 0)
    {
        ok = TRUE;
        while (ReadFile(f, buf, sizeof(buf), &rd, NULL) && rd > 0)
        {
            if (BCryptHashData(h, buf, rd, 0) != 0) { ok = FALSE; break; }
        }
        if (ok && BCryptFinishHash(h, out, 32, 0) != 0) ok = FALSE;
        BCryptDestroyHash(h);
    }
    CloseHandle(f);
    return ok;
}

static void sum_tree_sha256(BCRYPT_ALG_HANDLE alg, const WCHAR *dir, DWORD acc[16])
{
    WCHAR pat[MAX_PATH * 2];
    WIN32_FIND_DATAW fd;
    HANDLE fh;

    swprintf(pat, ARRAY_SIZE(pat), L"%s\\*", dir);
    fh = FindFirstFileW(pat, &fd);
    if (fh == INVALID_HANDLE_VALUE) return;
    do
    {
        WCHAR sub[MAX_PATH * 2];
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        swprintf(sub, ARRAY_SIZE(sub), L"%s\\%s", dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            sum_tree_sha256(alg, sub, acc);
        else
        {
            BYTE h[32];
            if (hash_file_sha256(alg, sub, h)) big_add_be256(acc, h);
        }
    } while (FindNextFileW(fh, &fd));
    FindClose(fh);
}

static const WCHAR *wcsistr_local(const WCHAR *hay, const WCHAR *ndl)
{
    size_t nlen = wcslen(ndl);
    if (!nlen) return hay;
    for (; *hay; hay++)
        if (!_wcsnicmp(hay, ndl, nlen)) return hay;
    return NULL;
}

static int try_delegate_pwsh(void)
{
    static const WCHAR pwsh_path[] = L"C:\\Program Files\\PowerShell\\7\\pwsh.exe";
    const WCHAR *full, *args;
    WCHAR *cmd;
    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    DWORD code = 0;

    if (GetFileAttributesW(pwsh_path) == INVALID_FILE_ATTRIBUTES) return -1;
    full = GetCommandLineW();
    args = full;
    if (*args == L'"') { args++; while (*args && *args != L'"') args++; if (*args == L'"') args++; }
    else { while (*args && *args != L' ' && *args != L'\t') args++; }
    cmd = malloc((wcslen(pwsh_path) + wcslen(args) + 8) * sizeof(WCHAR));
    if (!cmd) return -1;
    swprintf(cmd, wcslen(pwsh_path) + wcslen(args) + 8, L"\"%s\"%s", pwsh_path, args);
    if (!CreateProcessW(pwsh_path, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi))
    {
        free(cmd);
        return -1;
    }
    free(cmd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int)code;
}

static int try_run_start_process_cmd(const WCHAR *script)
{
    const WCHAR *p, *sp;
    WCHAR exe[MAX_PATH] = { 0 };
    WCHAR argbuf[2048] = { 0 };
    WCHAR cmdline[2560];
    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    DWORD code = 0;

    /* Optional SHA-256 BigInteger sum integrity check (used by Intel GFX SFX wrapper) */
    if ((p = wcsistr_local(script, L"BigInteger]::Parse('")) && wcsistr_local(script, L"SHA256"))
    {
        WCHAR expected[200] = { 0 }, actual[200] = { 0 };
        size_t k = 0;
        p += wcslen(L"BigInteger]::Parse('");
        while (*p && *p != L'\'' && k + 1 < ARRAY_SIZE(expected)) expected[k++] = *p++;
        if (k > 0)
        {
            BCRYPT_ALG_HANDLE alg = NULL;
            if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) == 0)
            {
                DWORD acc[16] = { 0 };
                sum_tree_sha256(alg, L".", acc);
                BCryptCloseAlgorithmProvider(alg, 0);
                big_to_dec(acc, actual, ARRAY_SIZE(actual));
                if (wcscmp(actual, expected) != 0)
                {
                    WINE_ERR("SHA256 integrity sum mismatch: got %s expected %s\n",
                             wine_dbgstr_w(actual), wine_dbgstr_w(expected));
                    return 1;
                }
                WINE_TRACE("SHA256 integrity sum verified OK\n");
            }
        }
    }

    sp = wcsistr_local(script, L"Start-Process ");
    if (!sp) return -1;
    sp += wcslen(L"Start-Process ");
    while (*sp == L' ' || *sp == L'\t') sp++;
    if (*sp == L'"' || *sp == L'\'')
    {
        WCHAR q = *sp++;
        size_t k = 0;
        while (*sp && *sp != q && k + 1 < ARRAY_SIZE(exe)) exe[k++] = *sp++;
        if (*sp == q) sp++;
    }
    else
    {
        size_t k = 0;
        while (*sp && *sp != L' ' && *sp != L'\t' && *sp != L';' && *sp != L'}' && k + 1 < ARRAY_SIZE(exe))
            exe[k++] = *sp++;
    }
    if (!exe[0]) return -1;

    /* Resolve $args from GetEnvironmentVariable('...', 'Process') if used */
    if (wcsistr_local(sp, L"-ArgumentList $args"))
    {
        const WCHAR *ev = wcsistr_local(script, L"GetEnvironmentVariable('");
        if (ev)
        {
            WCHAR envname[128] = { 0 };
            size_t k = 0;
            ev += wcslen(L"GetEnvironmentVariable('");
            while (*ev && *ev != L'\'' && k + 1 < ARRAY_SIZE(envname)) envname[k++] = *ev++;
            if (envname[0])
                GetEnvironmentVariableW(envname, argbuf, ARRAY_SIZE(argbuf));
        }
        /* WinRAR SFX sets sfxcmd to the full command line including the SFX exe name; strip argv[0] if present */
        if (argbuf[0])
        {
            const WCHAR *a = argbuf;
            while (*a == L' ' || *a == L'\t') a++;
            if (*a == L'"')
            {
                const WCHAR *end = wcschr(a + 1, L'"');
                if (end && end > a + 4 && !_wcsnicmp(end - 4, L".exe", 4))
                {
                    a = end + 1;
                    while (*a == L' ' || *a == L'\t') a++;
                    memmove(argbuf, a, (wcslen(a) + 1) * sizeof(WCHAR));
                }
            }
            else
            {
                const WCHAR *end = a;
                while (*end && *end != L' ' && *end != L'\t') end++;
                if (end > a + 4 && !_wcsnicmp(end - 4, L".exe", 4))
                {
                    while (*end == L' ' || *end == L'\t') end++;
                    memmove(argbuf, end, (wcslen(end) + 1) * sizeof(WCHAR));
                }
            }
        }
    }

    if (argbuf[0]) swprintf(cmdline, ARRAY_SIZE(cmdline), L"\"%s\" %s", exe, argbuf);
    else swprintf(cmdline, ARRAY_SIZE(cmdline), L"\"%s\"", exe);

    WINE_TRACE("launching %s\n", wine_dbgstr_w(cmdline));
    if (!CreateProcessW(NULL, cmdline, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi))
    {
        WINE_ERR("CreateProcessW(%s) failed: %lu\n", wine_dbgstr_w(cmdline), GetLastError());
        return 1;
    }
    if (wcsistr_local(sp, L"-Wait"))
    {
        WaitForSingleObject(pi.hProcess, INFINITE);
        GetExitCodeProcess(pi.hProcess, &code);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return (int)code;
}

int __cdecl wmain(int argc, WCHAR *argv[])
{
    int i, rc;

    rc = try_delegate_pwsh();
    if (rc >= 0) return rc;

    for (i = 1; i < argc; i++)
    {
        if ((!wcsicmp(argv[i], L"-command") || !wcsicmp(argv[i], L"-c")) && i + 1 < argc)
        {
            if (!wcscmp(argv[i + 1], L"-"))
            {
                char command[4096], *p;
                ++i;
                while (fgets(command, sizeof(command), stdin))
                {
                    p = command;
                    while (*p && !isspace((unsigned char)*p)) ++p;
                    *p = 0;
                    if (!stricmp(command, "exit")) break;
                }
                return 0;
            }
            rc = try_run_start_process_cmd(argv[i + 1]);
            if (rc >= 0) return rc;
        }
    }

    WINE_FIXME("stub.\n");
    for (i = 0; i < argc; i++)
        WINE_FIXME("argv[%d] %s\n", i, wine_dbgstr_w(argv[i]));
    return 0;
}
