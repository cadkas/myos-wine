/*
 * New Device installation API
 *
 * Copyright 2003 Ulrich Czekalla
 * MyOS: real DiInstallDriverW / DiUninstallDriverW with automatic WDDM Display driver activation
 *       and clean uninstallation back to MyOS' native graphics driver.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#include "windef.h"
#include "winerror.h"
#include "winbase.h"
#include "winnls.h"
#include "winuser.h"
#include "winreg.h"
#include "winsvc.h"
#include "cfgmgr32.h"
#include "setupapi.h"
#include "newdev.h"

BOOL WINAPI SetupGetInfDriverStoreLocationW(PCWSTR, PSP_ALTPLATFORM_INFO, PCWSTR, PWSTR, DWORD, PDWORD);

#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(setupapi);

static const WCHAR VIDEO_KEY[] = L"SYSTEM\\CurrentControlSet\\Control\\Video\\{4D794F53-0000-0000-0000-000000000001}\\0000";
static const WCHAR DISPLAY_CLASS_GUID_STR[] = L"{4d36e968-e325-11ce-bfc1-08002be10318}";
static const GUID  DISPLAY_CLASS_GUID = { 0x4d36e968, 0xe325, 0x11ce, { 0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18 } };

static UINT CALLBACK newdev_silent_cb(void *ctx, UINT notif, UINT_PTR p1, UINT_PTR p2)
{
    if (notif == SPFILENOTIFY_COPYERROR)
        return FILEOP_SKIP;
    return FILEOP_DOIT;
}

/* MyOS (0138): the INF's CopyFiles for places outside the driver store (System32, SysWOW64: AMD's display
 * library atiadlxx.dll, without which its OpenGL driver does not start).  What is there already stays - MyOS'
 * own vulkan-1.dll, OpenCL.dll and the files of an earlier installation. */
static BOOL is_wine_builtin_dll(const WCHAR *path)
{
    static const char sig[] = "Wine builtin DLL";
    char buf[0x40 + sizeof(sig)];
    DWORD got = 0;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);

    if (f == INVALID_HANDLE_VALUE) return FALSE;
    if (!ReadFile(f, buf, sizeof(buf), &got, NULL)) got = 0;
    CloseHandle(f);
    return got == sizeof(buf) && !memcmp(buf + 0x40, sig, sizeof(sig));
}

static UINT CALLBACK newdev_new_files_cb(void *ctx, UINT notif, UINT_PTR p1, UINT_PTR p2)
{
    if (notif == SPFILENOTIFY_STARTCOPY)
    {
        const FILEPATHS_W *fp = (const FILEPATHS_W *)p1;
        const WCHAR *name = wcsrchr(fp->Target, '\\');

        if (GetFileAttributesW(fp->Target) == INVALID_FILE_ATTRIBUTES) return FILEOP_DOIT;
        /* the Vulkan loader: Wine's knows no Windows driver, the package's takes its place (0146) */
        if (name && !_wcsicmp(name + 1, L"vulkan-1.dll") && is_wine_builtin_dll(fp->Target))
        {
            WCHAR bak[MAX_PATH];
            swprintf(bak, ARRAY_SIZE(bak), L"%s.myos.bak", fp->Target);
            if (MoveFileExW(fp->Target, bak, MOVEFILE_REPLACE_EXISTING)) return FILEOP_DOIT;
        }
        return FILEOP_SKIP;
    }
    if (notif == SPFILENOTIFY_COPYERROR || notif == SPFILENOTIFY_NEEDMEDIA) return FILEOP_SKIP;
    if (notif == SPFILENOTIFY_STARTDELETE || notif == SPFILENOTIFY_STARTRENAME) return FILEOP_SKIP;
    return FILEOP_DOIT;
}

static BOOL parse_inf_date_ft(const WCHAR *s, FILETIME *ft)
{
    SYSTEMTIME st = { 0 };
    int m = 0, d = 0, y = 0;
    if (!s || !*s) return FALSE;
    if (swscanf(s, L"%d/%d/%d", &m, &d, &y) != 3 && swscanf(s, L"%d-%d-%d", &m, &d, &y) != 3)
        return FALSE;
    if (y < 100) y += 2000;
    st.wYear = (WORD)y; st.wMonth = (WORD)m; st.wDay = (WORD)d;
    return SystemTimeToFileTime(&st, ft);
}

static void reg_set_sz(HKEY k, const WCHAR *name, const WCHAR *val)
{
    RegSetValueExW(k, name, 0, REG_SZ, (const BYTE *)val, (DWORD)((wcslen(val) + 1) * sizeof(WCHAR)));
}

static void reg_set_expand(HKEY k, const WCHAR *name, const WCHAR *val)
{
    RegSetValueExW(k, name, 0, REG_EXPAND_SZ, (const BYTE *)val, (DWORD)((wcslen(val) + 1) * sizeof(WCHAR)));
}

static void reg_set_dword(HKEY k, const WCHAR *name, DWORD v)
{
    RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE *)&v, sizeof(v));
}

static void write_gpu_cfg(const char *content)
{
    HANDLE f;
    DWORD wr = 0;
    CreateDirectoryW(L"C:\\MYOS", NULL);
    f = CreateFileW(L"C:\\MYOS\\GPU.CFG", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f != INVALID_HANDLE_VALUE)
    {
        WriteFile(f, content, (DWORD)strlen(content), &wr, NULL);
        CloseHandle(f);
    }
}

static void ensure_wddm_host_services(void)
{
    HKEY k;
    static const WCHAR hwid[] = L"ROOT\\MYOSPCI\0";

    if (!RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\DXGKrnl",
                         0, NULL, 0, KEY_ALL_ACCESS, NULL, &k, NULL))
    {
        reg_set_dword(k, L"Type", 1);
        reg_set_dword(k, L"Start", 3);
        reg_set_dword(k, L"ErrorControl", 1);
        reg_set_expand(k, L"ImagePath", L"\\SystemRoot\\System32\\drivers\\myosdxg.sys");
        RegCloseKey(k);
    }
    if (!RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\myospci",
                         0, NULL, 0, KEY_ALL_ACCESS, NULL, &k, NULL))
    {
        reg_set_dword(k, L"Type", 1);
        reg_set_dword(k, L"Start", 3);
        reg_set_dword(k, L"ErrorControl", 1);
        reg_set_expand(k, L"ImagePath", L"C:\\windows\\system32\\drivers\\myospci.sys");
        reg_set_sz(k, L"ObjectName", L"LocalSystem");
        RegCloseKey(k);
    }
    if (!RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Enum\\ROOT\\MYOSPCI\\0000",
                         0, NULL, 0, KEY_ALL_ACCESS, NULL, &k, NULL))
    {
        reg_set_sz(k, L"Service", L"myospci");
        RegSetValueExW(k, L"HardwareID", 0, REG_MULTI_SZ, (const BYTE *)hwid, sizeof(hwid));
        reg_set_sz(k, L"DeviceDesc", L"MyOS PCI bus");
        reg_set_sz(k, L"ClassGUID", L"{4d36e97d-e325-11ce-bfc1-08002be10318}");
        reg_set_dword(k, L"ConfigFlags", 0);
        RegCloseKey(k);
    }
}

static BOOL is_display_inf(HINF hinf)
{
    WCHAR cls[64] = { 0 }, guid[64] = { 0 };
    SetupGetLineTextW(NULL, hinf, L"Version", L"Class", cls, ARRAY_SIZE(cls), NULL);
    SetupGetLineTextW(NULL, hinf, L"Version", L"ClassGUID", guid, ARRAY_SIZE(guid), NULL);
    return !_wcsicmp(cls, L"Display") || !_wcsicmp(guid, DISPLAY_CLASS_GUID_STR);
}

static void parse_driver_ver(HINF hinf, WCHAR *date_out, DWORD dcap, WCHAR *ver_out, DWORD vcap)
{
    INFCONTEXT ctx;
    date_out[0] = 0; ver_out[0] = 0;
    if (SetupFindFirstLineW(hinf, L"Version", L"DriverVer", &ctx))
    {
        SetupGetStringFieldW(&ctx, 1, date_out, dcap, NULL);
        SetupGetStringFieldW(&ctx, 2, ver_out, vcap, NULL);
    }
}

static BOOL install_assoc_display_service(HINF hinf, const WCHAR *section_ext, const WCHAR *store_dir,
                                          WCHAR *svc_out, DWORD svc_cap, WCHAR *sys_out, DWORD sys_cap)
{
    WCHAR svc_sec[MAX_PATH], inst_sec[MAX_PATH], bin_path[MAX_PATH], dst_sys[MAX_PATH], img_path[MAX_PATH];
    const WCHAR *base;
    INFCONTEXT ctx;
    HKEY sk;

    svc_out[0] = 0; sys_out[0] = 0;
    swprintf(svc_sec, ARRAY_SIZE(svc_sec), L"%s.Services", section_ext);
    if (!SetupFindFirstLineW(hinf, svc_sec, L"AddService", &ctx))
        return FALSE;

    do
    {
        INT flags = 0;
        if (SetupGetIntField(&ctx, 2, &flags) && (flags & SPSVCINST_ASSOCSERVICE))
        {
            SetupGetStringFieldW(&ctx, 1, svc_out, svc_cap, NULL);
            SetupGetStringFieldW(&ctx, 3, inst_sec, ARRAY_SIZE(inst_sec), NULL);
            break;
        }
    } while (SetupFindNextMatchLineW(&ctx, L"AddService", &ctx));

    if (!svc_out[0] || !inst_sec[0]) return FALSE;

    bin_path[0] = 0;
    SetupGetLineTextW(NULL, hinf, inst_sec, L"ServiceBinary", bin_path, ARRAY_SIZE(bin_path), NULL);
    base = bin_path;
    for (const WCHAR *p = bin_path; *p; p++)
        if (*p == L'\\' || *p == L'/') base = p + 1;
    if (!*base) return FALSE;
    lstrcpynW(sys_out, base, sys_cap);

    /* Ensure the kernel miniport .sys is in C:\Windows\System32\drivers\ */
    {
        WCHAR src_sys[MAX_PATH], sysdir[MAX_PATH];
        GetSystemDirectoryW(sysdir, ARRAY_SIZE(sysdir));
        swprintf(dst_sys, ARRAY_SIZE(dst_sys), L"%s\\drivers\\%s", sysdir, base);
        if (GetFileAttributesW(bin_path) != INVALID_FILE_ATTRIBUTES)
            CopyFileW(bin_path, dst_sys, FALSE);
        else
        {
            swprintf(src_sys, ARRAY_SIZE(src_sys), L"%s\\%s", store_dir, base);
            if (GetFileAttributesW(src_sys) != INVALID_FILE_ATTRIBUTES)
                CopyFileW(src_sys, dst_sys, FALSE);
        }
    }

    /* Register kernel driver service + its AddReg values (skipping optional Win32 services) */
    swprintf(img_path, ARRAY_SIZE(img_path), L"\\SystemRoot\\System32\\drivers\\%s", base);
    {
        WCHAR sk_path[256];
        swprintf(sk_path, ARRAY_SIZE(sk_path), L"SYSTEM\\CurrentControlSet\\Services\\%s", svc_out);
        if (!RegCreateKeyExW(HKEY_LOCAL_MACHINE, sk_path, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &sk, NULL))
        {
            reg_set_dword(sk, L"Type", 1);
            reg_set_dword(sk, L"Start", 3);
            reg_set_dword(sk, L"ErrorControl", 1);
            reg_set_expand(sk, L"ImagePath", img_path);
            reg_set_sz(sk, L"ObjectName", L"LocalSystem");
            SetupInstallFromInfSectionW(NULL, hinf, inst_sec, SPINST_REGISTRY, sk, NULL, 0, NULL, NULL, NULL, NULL);
            RegCloseKey(sk);
        }
    }
    return TRUE;
}

/***********************************************************************
 *           InstallNewDevice (NEWDEV.@)
 */
BOOL WINAPI InstallNewDevice(HWND hwndParent, LPGUID ClassGuid, PDWORD pReboot)
{
    FIXME("Stub!\n");
    return TRUE;
}

/***********************************************************************
 *           InstallSelectedDriver (NEWDEV.@)
 */
BOOL WINAPI InstallSelectedDriver(HWND parent, HDEVINFO info, const WCHAR *reserved, BOOL backup, DWORD *reboot)
{
    FIXME("Stub! %p %p %s %u %p\n", parent, info, debugstr_w(reserved), backup, reboot);
    return TRUE;
}

/***********************************************************************
 *           UpdateDriverForPlugAndPlayDevicesA (NEWDEV.@)
 */
BOOL WINAPI UpdateDriverForPlugAndPlayDevicesA(HWND parent, const char *hardware_id,
        const char *inf_path, DWORD flags, BOOL *reboot)
{
    WCHAR hardware_idW[MAX_DEVICE_ID_LEN];
    WCHAR inf_pathW[MAX_PATH];

    MultiByteToWideChar(CP_ACP, 0, hardware_id, -1, hardware_idW, ARRAY_SIZE(hardware_idW));
    MultiByteToWideChar(CP_ACP, 0, inf_path, -1, inf_pathW, ARRAY_SIZE(inf_pathW));

    return UpdateDriverForPlugAndPlayDevicesW(parent, hardware_idW, inf_pathW, flags, reboot);
}

static BOOL hardware_id_matches(const WCHAR *id, const WCHAR *device_ids)
{
    while (*device_ids)
    {
        if (!_wcsicmp(id, device_ids))
            return TRUE;
        device_ids += lstrlenW(device_ids) + 1;
    }
    return FALSE;
}

BOOL WINAPI DiInstallDriverW(HWND parent, const WCHAR *inf_path, DWORD flags, BOOL *reboot);

/***********************************************************************
 *           UpdateDriverForPlugAndPlayDevicesW (NEWDEV.@)
 */
BOOL WINAPI UpdateDriverForPlugAndPlayDevicesW(HWND parent, const WCHAR *hardware_id,
        const WCHAR *inf_path, DWORD flags, BOOL *reboot)
{
    SP_DEVINSTALL_PARAMS_W params = {sizeof(params)};
    SP_DEVINFO_DATA device = {sizeof(device)};
    WCHAR *device_ids = NULL;
    DWORD size = 0, i, j;
    HDEVINFO set;

    static const DWORD dif_list[] =
    {
        DIF_SELECTBESTCOMPATDRV,
        DIF_ALLOW_INSTALL,
        DIF_INSTALLDEVICEFILES,
        DIF_REGISTER_COINSTALLERS,
        DIF_INSTALLINTERFACES,
        DIF_INSTALLDEVICE,
        DIF_NEWDEVICEWIZARD_FINISHINSTALL,
    };

    TRACE("parent %p, hardware_id %s, inf_path %s, flags %#lx, reboot %p.\n",
            parent, debugstr_w(hardware_id), debugstr_w(inf_path), flags, reboot);

    if (reboot) *reboot = FALSE;

    /* MyOS: route Display WDDM INF updates through our full DiInstallDriverW path */
    if (inf_path && *inf_path)
    {
        HINF hinf = SetupOpenInfFileW(inf_path, NULL, INF_STYLE_WIN4, NULL);
        if (hinf != INVALID_HANDLE_VALUE)
        {
            BOOL disp = is_display_inf(hinf);
            SetupCloseInfFile(hinf);
            if (disp)
                return DiInstallDriverW(parent, inf_path, 0, reboot);
        }
    }

    if ((set = SetupDiGetClassDevsW(NULL, NULL, 0, DIGCF_ALLCLASSES)) == INVALID_HANDLE_VALUE)
        return FALSE;

    for (i = 0; SetupDiEnumDeviceInfo(set, i, &device); ++i)
    {
        if (!SetupDiGetDeviceRegistryPropertyW(set, &device, SPDRP_HARDWAREID, NULL, (BYTE *)device_ids, size, &size))
        {
            if (GetLastError() != ERROR_INSUFFICIENT_BUFFER)
                continue;
            device_ids = realloc(device_ids, size);
            SetupDiGetDeviceRegistryPropertyW(set, &device, SPDRP_HARDWAREID, NULL, (BYTE *)device_ids, size, NULL);
        }

        if (!hardware_id_matches(hardware_id, device_ids))
            continue;

        if (!SetupDiGetDeviceInstallParamsW(set, &device, &params))
            continue;

        lstrcpyW(params.DriverPath, inf_path);
        params.Flags |= DI_ENUMSINGLEINF;
        if (!SetupDiSetDeviceInstallParamsW(set, &device, &params))
            continue;

        if (!SetupDiBuildDriverInfoList(set, &device, SPDIT_COMPATDRIVER))
            continue;

        for (j = 0; j < ARRAY_SIZE(dif_list); ++j)
        {
            if (!SetupDiCallClassInstaller(dif_list[j], set, &device) && GetLastError() != ERROR_DI_DO_DEFAULT)
                break;
        }
    }

    SetupDiDestroyDeviceInfoList(set);
    free(device_ids);
    return TRUE;
}

/* MyOS: register OpenCL ICD DLLs from DriverStore (Intel/AMD/Nvidia) and copy loaders if bundled */
static void register_compute_runtimes(const WCHAR *store_dir, HKEY vkey)
{
    static const struct { const WCHAR *dll; BOOL wow64; } ocl_icds[] = {
        { L"igdrcl64.dll",  FALSE }, { L"igdrcl32.dll",  TRUE },
        { L"amdocl64.dll",  FALSE }, { L"amdocl.dll",    TRUE },
        { L"nvopencl64.dll",FALSE }, { L"nvopencl32.dll",TRUE },
    };
    WCHAR win_dir[MAX_PATH], sysdir[MAX_PATH], wowdir[MAX_PATH], src[MAX_PATH], dst[MAX_PATH], bak[MAX_PATH];
    unsigned i;

    GetWindowsDirectoryW(win_dir, ARRAY_SIZE(win_dir));
    swprintf(sysdir, ARRAY_SIZE(sysdir), L"%s\\System32", win_dir);
    swprintf(wowdir, ARRAY_SIZE(wowdir), L"%s\\SysWOW64", win_dir);

    /* 32-bit Vulkan loader if bundled alongside 64-bit */
    swprintf(src, ARRAY_SIZE(src), L"%s\\vulkan-1-32.dll", store_dir);
    swprintf(dst, ARRAY_SIZE(dst), L"%s\\vulkan-1.dll", wowdir);
    swprintf(bak, ARRAY_SIZE(bak), L"%s\\vulkan-1.dll.myos.bak", wowdir);
    if (GetFileAttributesW(src) != INVALID_FILE_ATTRIBUTES)
    {
        if (GetFileAttributesW(bak) == INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesW(dst) != INVALID_FILE_ATTRIBUTES)
            CopyFileW(dst, bak, TRUE);
        CopyFileW(src, dst, FALSE);
    }

    /* Nvidia CUDA loader DLLs -> System32\nvcuda.dll / SysWOW64\nvcuda.dll */
    swprintf(src, ARRAY_SIZE(src), L"%s\\nvcuda_loader64.dll", store_dir);
    swprintf(dst, ARRAY_SIZE(dst), L"%s\\nvcuda.dll", sysdir);
    if (GetFileAttributesW(src) != INVALID_FILE_ATTRIBUTES)
        CopyFileW(src, dst, FALSE);
    swprintf(src, ARRAY_SIZE(src), L"%s\\nvcuda_loader32.dll", store_dir);
    swprintf(dst, ARRAY_SIZE(dst), L"%s\\nvcuda.dll", wowdir);
    if (GetFileAttributesW(src) != INVALID_FILE_ATTRIBUTES)
        CopyFileW(src, dst, FALSE);

    /* OpenCL ICD loader if shipped in package and missing in System32 / SysWOW64 */
    swprintf(src, ARRAY_SIZE(src), L"%s\\OpenCL64.dll", store_dir);
    if (GetFileAttributesW(src) == INVALID_FILE_ATTRIBUTES)
        swprintf(src, ARRAY_SIZE(src), L"%s\\OpenCL.dll", store_dir);
    swprintf(dst, ARRAY_SIZE(dst), L"%s\\OpenCL.dll", sysdir);
    if (GetFileAttributesW(src) != INVALID_FILE_ATTRIBUTES &&
        GetFileAttributesW(dst) == INVALID_FILE_ATTRIBUTES)
        CopyFileW(src, dst, FALSE);

    swprintf(src, ARRAY_SIZE(src), L"%s\\OpenCL32.dll", store_dir);
    swprintf(dst, ARRAY_SIZE(dst), L"%s\\OpenCL.dll", wowdir);
    if (GetFileAttributesW(src) != INVALID_FILE_ATTRIBUTES &&
        GetFileAttributesW(dst) == INVALID_FILE_ATTRIBUTES)
        CopyFileW(src, dst, FALSE);

    /* Register any vendor OpenCL ICD found in store_dir under Khronos\OpenCL\Vendors */
    for (i = 0; i < ARRAY_SIZE(ocl_icds); ++i)
    {
        swprintf(src, ARRAY_SIZE(src), L"%s\\%s", store_dir, ocl_icds[i].dll);
        if (GetFileAttributesW(src) != INVALID_FILE_ATTRIBUTES)
        {
            HKEY vk = NULL;
            DWORD zero = 0;
            const WCHAR *keypath = ocl_icds[i].wow64
                ? L"SOFTWARE\\WOW6432Node\\Khronos\\OpenCL\\Vendors"
                : L"SOFTWARE\\Khronos\\OpenCL\\Vendors";
            if (!RegCreateKeyExW(HKEY_LOCAL_MACHINE, keypath, 0, NULL, 0,
                                 KEY_SET_VALUE | KEY_WOW64_64KEY, NULL, &vk, NULL))
            {
                RegSetValueExW(vk, src, 0, REG_DWORD, (const BYTE *)&zero, sizeof(zero));
                RegCloseKey(vk);
            }
        }
    }

    /* Intel compute runtime verifies DriverStorePathForComputeRuntime against loaded DLL dir */
    if (vkey)
    {
        WCHAR igdr[MAX_PATH], ze[MAX_PATH];
        swprintf(igdr, ARRAY_SIZE(igdr), L"%s\\igdrcl64.dll", store_dir);
        swprintf(ze, ARRAY_SIZE(ze), L"%s\\ze_intel_gpu64.dll", store_dir);
        if (GetFileAttributesW(igdr) != INVALID_FILE_ATTRIBUTES ||
            GetFileAttributesW(ze) != INVALID_FILE_ATTRIBUTES)
        {
            reg_set_sz(vkey, L"DriverStorePathForComputeRuntime", store_dir);
        }
    }
}

/***********************************************************************
 *           DiInstallDriverW (NEWDEV.@)
 */
BOOL WINAPI DiInstallDriverW(HWND parent, const WCHAR *inf_path, DWORD flags, BOOL *reboot)
{
    WCHAR oem_inf[MAX_PATH] = { 0 }, store_inf[MAX_PATH] = { 0 }, store_dir[MAX_PATH] = { 0 };
    WCHAR *oem_file = NULL, *slash;
    HINF hinf;
    BOOL disp;

    TRACE("parent %p, inf_path %s, flags %#lx, reboot %p.\n", parent, debugstr_w(inf_path), flags, reboot);
    if (reboot) *reboot = FALSE;
    if (!inf_path || !*inf_path) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }

    /* 1. Stage package into DriverStore + C:\Windows\INF */
    if (!SetupCopyOEMInfW(inf_path, NULL, SPOST_NONE, 0, oem_inf, ARRAY_SIZE(oem_inf), NULL, &oem_file))
    {
        WARN("SetupCopyOEMInfW(%s) failed: %lu (falling back to source path)\n", debugstr_w(inf_path), GetLastError());
        lstrcpynW(oem_inf, inf_path, ARRAY_SIZE(oem_inf));
        oem_file = wcsrchr(oem_inf, L'\\');
        oem_file = oem_file ? oem_file + 1 : oem_inf;
    }

    if (!SetupGetInfDriverStoreLocationW(oem_inf, NULL, NULL, store_inf, ARRAY_SIZE(store_inf), NULL))
        lstrcpynW(store_inf, inf_path, ARRAY_SIZE(store_inf));
    lstrcpynW(store_dir, store_inf, ARRAY_SIZE(store_dir));
    if ((slash = wcsrchr(store_dir, L'\\'))) *slash = 0;

    hinf = SetupOpenInfFileW(store_inf, NULL, INF_STYLE_WIN4, NULL);
    if (hinf == INVALID_HANDLE_VALUE)
        hinf = SetupOpenInfFileW(inf_path, NULL, INF_STYLE_WIN4, NULL);
    if (hinf == INVALID_HANDLE_VALUE)
        return FALSE;

    disp = is_display_inf(hinf);
    if (!disp)
    {
        register_compute_runtimes(store_dir, NULL);
        SetupCloseInfFile(hinf);
        TRACE("Non-display INF %s staged to %s.\n", debugstr_w(inf_path), debugstr_w(oem_inf));
        return TRUE;
    }

    /* 2. Display-class WDDM driver: match GPU in Enum\PCI and activate WDDM driver host */
    SetupSetDirectoryIdW(hinf, 13, store_dir);
    {
        WCHAR provider[128] = { 0 }, drv_date[64] = { 0 }, drv_ver[64] = { 0 };
        HDEVINFO set;
        SP_DEVINFO_DATA dev = { sizeof(dev) };
        DWORD i;
        BOOL installed_any = FALSE;
        WCHAR svc_name[128] = { 0 }, sys_name[128] = { 0 };

        SetupGetLineTextW(NULL, hinf, L"Version", L"Provider", provider, ARRAY_SIZE(provider), NULL);
        parse_driver_ver(hinf, drv_date, ARRAY_SIZE(drv_date), drv_ver, ARRAY_SIZE(drv_ver));

        set = SetupDiGetClassDevsW(&DISPLAY_CLASS_GUID, NULL, NULL, 0);
        if (set == INVALID_HANDLE_VALUE)
            set = SetupDiGetClassDevsW(NULL, L"PCI", NULL, DIGCF_ALLCLASSES);

        if (set != INVALID_HANDLE_VALUE)
        {
            for (i = 0; SetupDiEnumDeviceInfo(set, i, &dev); ++i)
            {
                SP_DEVINSTALL_PARAMS_W params = { sizeof(params) };
                SP_DRVINFO_DATA_W drv = { sizeof(drv) };
                BYTE det_buf[sizeof(SP_DRVINFO_DETAIL_DATA_W) + 512];
                SP_DRVINFO_DETAIL_DATA_W *det = (SP_DRVINFO_DETAIL_DATA_W *)det_buf;
                WCHAR section_ext[MAX_PATH] = { 0 };
                WCHAR inst_id[MAX_DEVICE_ID_LEN] = { 0 };
                HKEY vkey = NULL, drvkey = INVALID_HANDLE_VALUE;

                if (!SetupDiGetDeviceInstallParamsW(set, &dev, &params)) continue;
                lstrcpynW(params.DriverPath, store_inf, ARRAY_SIZE(params.DriverPath));
                params.Flags |= DI_ENUMSINGLEINF;
                if (!SetupDiSetDeviceInstallParamsW(set, &dev, &params)) continue;
                if (!SetupDiBuildDriverInfoList(set, &dev, SPDIT_COMPATDRIVER)) continue;
                if (!SetupDiEnumDriverInfoW(set, &dev, SPDIT_COMPATDRIVER, 0, &drv)) continue;

                memset(det_buf, 0, sizeof(det_buf));
                det->cbSize = sizeof(*det);
                if (!SetupDiGetDriverInfoDetailW(set, &dev, &drv, det, sizeof(det_buf), NULL) &&
                    GetLastError() != ERROR_INSUFFICIENT_BUFFER)
                    continue;

                if (!SetupDiGetActualSectionToInstallW(hinf, det->SectionName, section_ext,
                                                       ARRAY_SIZE(section_ext), NULL, NULL))
                    lstrcpynW(section_ext, det->SectionName, ARRAY_SIZE(section_ext));

                TRACE("Installing WDDM display model [%s] from %s (store %s)\n",
                      debugstr_w(section_ext), debugstr_w(store_inf), debugstr_w(store_dir));

                /* MyOS (0379): the card can be in the list more than once, with entries of earlier starts (another instance number, another subsystem).  All that
                 * match get the driver: with the first one only, Nvidia's setup found none at the card that is there and ended with an error (RTX 3050).
                 * Files, service and the system's settings: once. */
                if (installed_any) goto bind_device;

                /* Write INF AddReg into Control\Video\...\0000 (files are already staged in store_dir) */
                if (!RegCreateKeyExW(HKEY_LOCAL_MACHINE, VIDEO_KEY, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &vkey, NULL))
                {
                    SetupInstallFromInfSectionW(NULL, hinf, section_ext, SPINST_REGISTRY,
                                                vkey, store_dir, SP_COPY_NEWER_ONLY, newdev_silent_cb, NULL, NULL, NULL);
                }

                if (!SetupInstallFromInfSectionW(NULL, hinf, section_ext, SPINST_FILES, NULL, store_dir, 0,
                                                 newdev_new_files_cb, NULL, NULL, NULL))
                    ERR("copying the files of [%s] failed: %lu\n", debugstr_w(section_ext), GetLastError());

                /* Ensure vulkan-1.dll in System32 if package shipped vulkan-1-64.dll (back up MyOS/Wine loader first) */
                {
                    WCHAR src_vk[MAX_PATH], dst_vk[MAX_PATH], bak_vk[MAX_PATH], sysdir[MAX_PATH];
                    GetSystemDirectoryW(sysdir, ARRAY_SIZE(sysdir));
                    swprintf(dst_vk, ARRAY_SIZE(dst_vk), L"%s\\vulkan-1.dll", sysdir);
                    swprintf(bak_vk, ARRAY_SIZE(bak_vk), L"%s\\vulkan-1.dll.myos.bak", sysdir);
                    swprintf(src_vk, ARRAY_SIZE(src_vk), L"%s\\vulkan-1-64.dll", store_dir);
                    if (GetFileAttributesW(src_vk) != INVALID_FILE_ATTRIBUTES)
                    {
                        if (GetFileAttributesW(bak_vk) == INVALID_FILE_ATTRIBUTES &&
                            GetFileAttributesW(dst_vk) != INVALID_FILE_ATTRIBUTES)
                            CopyFileW(dst_vk, bak_vk, TRUE);
                        CopyFileW(src_vk, dst_vk, FALSE);
                    }
                }

                /* Install only the associated kernel display miniport service (SPSVCINST_ASSOCSERVICE) */
                install_assoc_display_service(hinf, section_ext, store_dir,
                                              svc_name, ARRAY_SIZE(svc_name), sys_name, ARRAY_SIZE(sys_name));

bind_device:
                /* Use the actual PCI hardware ID of this display adapter */
                {
                    WCHAR dev_hwid[256] = { 0 };
                    if (!SetupDiGetDeviceRegistryPropertyW(set, &dev, SPDRP_HARDWAREID, NULL, (BYTE *)dev_hwid, sizeof(dev_hwid), NULL) || !dev_hwid[0])
                        lstrcpynW(dev_hwid, det->HardwareID, ARRAY_SIZE(dev_hwid));

                    /* Populate Class\{4d36e968...}\0000 driver key so plugplay recognises the installed driver */
                    drvkey = SetupDiCreateDevRegKeyW(set, &dev, DICS_FLAG_GLOBAL, 0, DIREG_DRV, NULL, NULL);
                    if (drvkey != INVALID_HANDLE_VALUE)
                    {
                        FILETIME dft;
                        reg_set_sz(drvkey, L"InfPath", oem_file);
                        reg_set_sz(drvkey, L"InfSection", det->SectionName);
                        reg_set_sz(drvkey, L"DriverDesc", drv.Description);
                        if (drv_ver[0]) reg_set_sz(drvkey, L"DriverVersion", drv_ver);
                        if (drv_date[0]) reg_set_sz(drvkey, L"DriverDate", drv_date);
                        if (parse_inf_date_ft(drv_date, &dft))
                            RegSetValueExW(drvkey, L"DriverDateData", 0, REG_BINARY, (const BYTE *)&dft, sizeof(dft));
                        if (provider[0]) reg_set_sz(drvkey, L"ProviderName", provider);
                        if (dev_hwid[0]) reg_set_sz(drvkey, L"MatchingDeviceId", dev_hwid);
                        RegCloseKey(drvkey);
                    }

                    /* Also update unified DEVPKEY_Device_Driver* properties so SetupDiGetDevicePropertyW matches */
                    {
                        static const DEVPROPKEY pk_date = { { 0xa8b865dd, 0x2e3d, 0x4094, { 0xad,0x97,0xe5,0x93,0xa7,0x0c,0x75,0xd6 } }, 2 };
                        static const DEVPROPKEY pk_ver  = { { 0xa8b865dd, 0x2e3d, 0x4094, { 0xad,0x97,0xe5,0x93,0xa7,0x0c,0x75,0xd6 } }, 3 };
                        static const DEVPROPKEY pk_desc = { { 0xa8b865dd, 0x2e3d, 0x4094, { 0xad,0x97,0xe5,0x93,0xa7,0x0c,0x75,0xd6 } }, 4 };
                        static const DEVPROPKEY pk_inf  = { { 0xa8b865dd, 0x2e3d, 0x4094, { 0xad,0x97,0xe5,0x93,0xa7,0x0c,0x75,0xd6 } }, 5 };
                        static const DEVPROPKEY pk_sec  = { { 0xa8b865dd, 0x2e3d, 0x4094, { 0xad,0x97,0xe5,0x93,0xa7,0x0c,0x75,0xd6 } }, 6 };
                        static const DEVPROPKEY pk_mid  = { { 0xa8b865dd, 0x2e3d, 0x4094, { 0xad,0x97,0xe5,0x93,0xa7,0x0c,0x75,0xd6 } }, 8 };
                        static const DEVPROPKEY pk_prov = { { 0xa8b865dd, 0x2e3d, 0x4094, { 0xad,0x97,0xe5,0x93,0xa7,0x0c,0x75,0xd6 } }, 9 };
                        FILETIME dft;
                        if (parse_inf_date_ft(drv_date, &dft))
                            SetupDiSetDevicePropertyW(set, &dev, &pk_date, DEVPROP_TYPE_FILETIME, (const BYTE *)&dft, sizeof(dft), 0);
                        if (drv_ver[0])
                            SetupDiSetDevicePropertyW(set, &dev, &pk_ver, DEVPROP_TYPE_STRING, (const BYTE *)drv_ver, (DWORD)((wcslen(drv_ver) + 1) * sizeof(WCHAR)), 0);
                        if (drv.Description[0])
                            SetupDiSetDevicePropertyW(set, &dev, &pk_desc, DEVPROP_TYPE_STRING, (const BYTE *)drv.Description, (DWORD)((wcslen(drv.Description) + 1) * sizeof(WCHAR)), 0);
                        if (oem_file && *oem_file)
                            SetupDiSetDevicePropertyW(set, &dev, &pk_inf, DEVPROP_TYPE_STRING, (const BYTE *)oem_file, (DWORD)((wcslen(oem_file) + 1) * sizeof(WCHAR)), 0);
                        if (det->SectionName[0])
                            SetupDiSetDevicePropertyW(set, &dev, &pk_sec, DEVPROP_TYPE_STRING, (const BYTE *)det->SectionName, (DWORD)((wcslen(det->SectionName) + 1) * sizeof(WCHAR)), 0);
                        if (dev_hwid[0])
                            SetupDiSetDevicePropertyW(set, &dev, &pk_mid, DEVPROP_TYPE_STRING, (const BYTE *)dev_hwid, (DWORD)((wcslen(dev_hwid) + 1) * sizeof(WCHAR)), 0);
                        if (provider[0])
                            SetupDiSetDevicePropertyW(set, &dev, &pk_prov, DEVPROP_TYPE_STRING, (const BYTE *)provider, (DWORD)((wcslen(provider) + 1) * sizeof(WCHAR)), 0);
                    }
                }

                /* Bind Service + DeviceDesc on Enum\PCI device key so plugplay loads miniport directly on boot */
                if (SetupDiGetDeviceInstanceIdW(set, &dev, inst_id, ARRAY_SIZE(inst_id), NULL))
                {
                    WCHAR ep[320];
                    HKEY ek;
                    swprintf(ep, ARRAY_SIZE(ep), L"SYSTEM\\CurrentControlSet\\Enum\\%s", inst_id);
                    if (!RegOpenKeyExW(HKEY_LOCAL_MACHINE, ep, 0, KEY_ALL_ACCESS, &ek))
                    {
                        if (svc_name[0]) reg_set_sz(ek, L"Service", svc_name);
                        if (drv.Description[0]) reg_set_sz(ek, L"DeviceDesc", drv.Description);
                        RegCloseKey(ek);
                    }
                }

                if (installed_any) continue;

                /* Save MyOS WDDM metadata in Control\Video\...\0000 for myosdxg, Device Manager & Settings */
                if (vkey)
                {
                    static const WCHAR *const vk_vals[] = { L"VulkanDriverName", L"VulkanDriverNameWow" };
                    unsigned vi;
                    for (vi = 0; vi < ARRAY_SIZE(vk_vals); ++vi)
                    {
                        WCHAR vk_json[MAX_PATH + 2];
                        DWORD vk_sz = sizeof(vk_json) - 2 * sizeof(WCHAR), vk_type = 0;
                        if (!RegQueryValueExW(vkey, vk_vals[vi], NULL, &vk_type, (BYTE *)vk_json, &vk_sz) && vk_type == REG_SZ)
                        {
                            DWORD wc = vk_sz / sizeof(WCHAR);
                            while (wc > 0 && vk_json[wc - 1] == 0) wc--;
                            vk_json[wc] = 0; vk_json[wc + 1] = 0;
                            RegSetValueExW(vkey, vk_vals[vi], 0, REG_MULTI_SZ, (const BYTE *)vk_json, (wc + 2) * sizeof(WCHAR));
                        }
                    }
                    register_compute_runtimes(store_dir, vkey);
                    reg_set_sz(vkey, L"MyosDriverStore", store_dir);
                    if (drv.Description[0]) reg_set_sz(vkey, L"DriverDesc", drv.Description);
                    if (drv_ver[0]) reg_set_sz(vkey, L"DriverVersion", drv_ver);
                    if (drv_date[0]) reg_set_sz(vkey, L"DriverDate", drv_date);
                    if (provider[0]) reg_set_sz(vkey, L"ProviderName", provider);
                    reg_set_sz(vkey, L"InfPath", oem_file);
                    if (svc_name[0]) reg_set_sz(vkey, L"Service", svc_name);
                    if (sys_name[0]) reg_set_sz(vkey, L"DriverFile", sys_name);
                    reg_set_dword(vkey, L"WddmInstalled", 1);
                    RegCloseKey(vkey);
                }

                /* Remove any legacy dev myosigfx.inf so plugplay never conflicts */
                DeleteFileW(L"C:\\WINDOWS\\INF\\myosigfx.inf");

                /* Enable DXGKrnl + myospci and switch C:\MYOS\GPU.CFG to wddm=1 for next reboot */
                ensure_wddm_host_services();
                write_gpu_cfg("wddm=1\r\n");
                installed_any = TRUE;
            }
            SetupDiDestroyDeviceInfoList(set);
        }

        SetupSetDirectoryIdW(hinf, 13, NULL);
        SetupCloseInfFile(hinf);
        if (installed_any && reboot) *reboot = TRUE;
        SetLastError(ERROR_SUCCESS);
        return TRUE;
    }
}

/***********************************************************************
 *           DiInstallDriverA (NEWDEV.@)
 */
BOOL WINAPI DiInstallDriverA(HWND parent, const char *inf_path, DWORD flags, BOOL *reboot)
{
    WCHAR infW[MAX_PATH];
    if (!inf_path) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    MultiByteToWideChar(CP_ACP, 0, inf_path, -1, infW, ARRAY_SIZE(infW));
    return DiInstallDriverW(parent, infW, flags, reboot);
}

static void uninstall_wddm_display_state(void)
{
    HKEY vk, pk;
    WCHAR svc[128] = { 0 }, infp[MAX_PATH] = { 0 }, drvfile[128] = { 0 };
    DWORD sz;

    if (!RegOpenKeyExW(HKEY_LOCAL_MACHINE, VIDEO_KEY, 0, KEY_ALL_ACCESS, &vk))
    {
        sz = sizeof(svc);
        RegQueryValueExW(vk, L"Service", NULL, NULL, (BYTE *)svc, &sz);
        sz = sizeof(infp);
        RegQueryValueExW(vk, L"InfPath", NULL, NULL, (BYTE *)infp, &sz);
        sz = sizeof(drvfile);
        RegQueryValueExW(vk, L"DriverFile", NULL, NULL, (BYTE *)drvfile, &sz);

        RegDeleteValueW(vk, L"VulkanDriverName");
        RegDeleteValueW(vk, L"VulkanDriverNameWow");
        RegDeleteValueW(vk, L"OpenGLDriverName");
        RegDeleteValueW(vk, L"OpenGLDriverNameWow");
        RegDeleteValueW(vk, L"MyosDriverStore");
        RegDeleteValueW(vk, L"WddmInstalled");
        RegDeleteValueW(vk, L"Service");
        RegDeleteValueW(vk, L"InfPath");
        RegDeleteValueW(vk, L"DriverDesc");
        RegDeleteValueW(vk, L"DriverVersion");
        RegDeleteValueW(vk, L"DriverDate");
        RegDeleteValueW(vk, L"ProviderName");
        RegDeleteValueW(vk, L"DriverFile");
        RegCloseKey(vk);
    }

    if (infp[0]) SetupUninstallOEMInfW(infp, SUOI_FORCEDELETE, NULL);
    DeleteFileW(L"C:\\WINDOWS\\INF\\myosigfx.inf");

    if (svc[0])
    {
        WCHAR sp[256];
        swprintf(sp, ARRAY_SIZE(sp), L"SYSTEM\\CurrentControlSet\\Services\\%s", svc);
        RegDeleteTreeW(HKEY_LOCAL_MACHINE, sp);
    }

    /* Clear Service & Driver on Display PCI devices in Enum\PCI */
    if (!RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Enum\\PCI", 0, KEY_ALL_ACCESS, &pk))
    {
        WCHAR devk[128];
        DWORD idx = 0, n;
        BOOL other_pci_drv = FALSE;
        for (;; idx++)
        {
            HKEY dk;
            n = ARRAY_SIZE(devk);
            if (RegEnumKeyExW(pk, idx, devk, &n, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
            if (!RegOpenKeyExW(pk, devk, 0, KEY_ALL_ACCESS, &dk))
            {
                WCHAR instk[128];
                DWORD j = 0, m;
                for (;; j++)
                {
                    HKEY ik;
                    m = ARRAY_SIZE(instk);
                    if (RegEnumKeyExW(dk, j, instk, &m, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
                    if (!RegOpenKeyExW(dk, instk, 0, KEY_ALL_ACCESS, &ik))
                    {
                        WCHAR cls[64] = { 0 }, dsvc[128] = { 0 };
                        DWORD cs = sizeof(cls), ss = sizeof(dsvc);
                        RegQueryValueExW(ik, L"Class", NULL, NULL, (BYTE *)cls, &cs);
                        RegQueryValueExW(ik, L"Service", NULL, NULL, (BYTE *)dsvc, &ss);
                        if (!_wcsicmp(cls, L"Display") || (svc[0] && !_wcsicmp(dsvc, svc)))
                        {
                            RegDeleteValueW(ik, L"Service");
                            RegDeleteValueW(ik, L"Driver");
                        }
                        else if (dsvc[0])
                        {
                            other_pci_drv = TRUE;
                        }
                        RegCloseKey(ik);
                    }
                }
                RegCloseKey(dk);
            }
        }
        RegCloseKey(pk);

        /* Disable myospci when no other Windows PCI driver remains */
        if (!other_pci_drv)
        {
            RegDeleteTreeW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Enum\\ROOT\\MYOSPCI");
            RegDeleteTreeW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\myospci");
        }
    }

    /* Clear Display class software subkeys (0000, 0001, ...) */
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}\\0000");
    RegDeleteTreeW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Class\\{4d36e968-e325-11ce-bfc1-08002be10318}\\0001");

    /* Remove installed display miniport .sys and restore original MyOS/Wine vulkan-1.dll if backed up */
    {
        WCHAR sysdir[MAX_PATH], dst_vk[MAX_PATH], bak_vk[MAX_PATH], sys_p[MAX_PATH];
        unsigned int i;
        GetSystemDirectoryW(sysdir, ARRAY_SIZE(sysdir));
        if (drvfile[0] && _wcsicmp(drvfile, L"myosdxg.sys") && _wcsicmp(drvfile, L"myospci.sys"))
        {
            swprintf(sys_p, ARRAY_SIZE(sys_p), L"%s\\drivers\\%s", sysdir, drvfile);
            DeleteFileW(sys_p);
        }
        for (i = 0; i < 2; i++)     /* the 64-bit loader, then the 32-bit one */
        {
            if (i && !GetSystemWow64DirectoryW(sysdir, ARRAY_SIZE(sysdir))) break;
            swprintf(dst_vk, ARRAY_SIZE(dst_vk), L"%s\\vulkan-1.dll", sysdir);
            swprintf(bak_vk, ARRAY_SIZE(bak_vk), L"%s\\vulkan-1.dll.myos.bak", sysdir);
            if (GetFileAttributesW(bak_vk) != INVALID_FILE_ATTRIBUTES)
            {
                if (CopyFileW(bak_vk, dst_vk, FALSE))
                    DeleteFileW(bak_vk);
            }
        }
    }

    /* Switch back to MyOS' own Intel GPU driver for next reboot */
    write_gpu_cfg("driver=1\r\n");
}

/***********************************************************************
 *           DiUninstallDriverW (NEWDEV.@)
 */
BOOL WINAPI DiUninstallDriverW(HWND parent, const WCHAR *inf_path, DWORD flags, BOOL *reboot)
{
    const WCHAR *base;
    BOOL disp = FALSE;
    WCHAR active_inf[MAX_PATH] = { 0 };
    HKEY vk;

    TRACE("parent %p, inf_path %s, flags %#lx, reboot %p.\n", parent, debugstr_w(inf_path), flags, reboot);
    if (reboot) *reboot = FALSE;
    if (!inf_path || !*inf_path) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }

    base = inf_path;
    for (const WCHAR *p = inf_path; *p; p++)
        if (*p == L'\\' || *p == L'/') base = p + 1;

    if (!_wcsicmp(inf_path, L"myos-wddm-uninstall"))
    {
        uninstall_wddm_display_state();
        if (reboot) *reboot = TRUE;
        return TRUE;
    }

    if (!RegOpenKeyExW(HKEY_LOCAL_MACHINE, VIDEO_KEY, 0, KEY_READ, &vk))
    {
        DWORD sz = sizeof(active_inf);
        RegQueryValueExW(vk, L"InfPath", NULL, NULL, (BYTE *)active_inf, &sz);
        RegCloseKey(vk);
    }
    if (active_inf[0] && !_wcsicmp(base, active_inf))
        disp = TRUE;
    else
    {
        HINF hinf = SetupOpenInfFileW(inf_path, NULL, INF_STYLE_WIN4, NULL);
        if (hinf != INVALID_HANDLE_VALUE)
        {
            disp = is_display_inf(hinf);
            SetupCloseInfFile(hinf);
        }
    }

    SetupUninstallOEMInfW(base, SUOI_FORCEDELETE, NULL);
    if (disp)
    {
        uninstall_wddm_display_state();
        if (reboot) *reboot = TRUE;
    }
    return TRUE;
}

/***********************************************************************
 *           DiUninstallDriverA (NEWDEV.@)
 */
BOOL WINAPI DiUninstallDriverA(HWND parent, const char *inf_path, DWORD flags, BOOL *reboot)
{
    WCHAR infW[MAX_PATH];
    if (!inf_path) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    MultiByteToWideChar(CP_ACP, 0, inf_path, -1, infW, ARRAY_SIZE(infW));
    return DiUninstallDriverW(parent, infW, flags, reboot);
}

BOOL WINAPI DiInstallDevice(HWND parent, HDEVINFO devinfo, SP_DEVINFO_DATA *devdata,
        SP_DRVINFO_DATA_W *drvdata, DWORD flags, BOOL *reboot)
{
    TRACE("%p %p %p %p %#lx %p\n", parent, devinfo, devdata, drvdata, flags, reboot);
    if (reboot) *reboot = FALSE;
    if (devinfo && devdata && drvdata)
    {
        BYTE buf[sizeof(SP_DRVINFO_DETAIL_DATA_W) + 512];
        SP_DRVINFO_DETAIL_DATA_W *det = (SP_DRVINFO_DETAIL_DATA_W *)buf;
        memset(buf, 0, sizeof(buf));
        det->cbSize = sizeof(*det);
        if ((SetupDiGetDriverInfoDetailW(devinfo, devdata, drvdata, det, sizeof(buf), NULL) ||
             GetLastError() == ERROR_INSUFFICIENT_BUFFER) && det->InfFileName[0])
        {
            return DiInstallDriverW(parent, det->InfFileName, 0, reboot);
        }
    }
    return TRUE;
}

BOOL WINAPI DiUninstallDevice(HWND parent, HDEVINFO devinfo, SP_DEVINFO_DATA *devdata,
        DWORD flags, BOOL *reboot)
{
    TRACE("%p %p %p %#lx %p\n", parent, devinfo, devdata, flags, reboot);
    uninstall_wddm_display_state();
    if (reboot) *reboot = TRUE;
    return TRUE;
}

BOOL WINAPI DiRollbackDriver(HDEVINFO devinfo, SP_DEVINFO_DATA *devdata, HWND parent,
        DWORD flags, BOOL *reboot)
{
    TRACE("%p %p %p %#lx %p\n", devinfo, devdata, parent, flags, reboot);
    uninstall_wddm_display_state();
    if (reboot) *reboot = TRUE;
    return TRUE;
}
