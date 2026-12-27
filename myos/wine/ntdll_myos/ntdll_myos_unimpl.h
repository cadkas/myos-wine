/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_unimpl.h: what a function answers that Wine has only the name of (16000 of them in 360 libraries).
 *
 * Wine ends a program that calls one (exception 0x80000100).  Windows has all of them, so programs count on their being there: Word, Excel and Acrobat
 * give up at their start when GetProcAddress does not find OleCreateLinkEx (2026-12-23/24, never again answer "there is none"), others call one without
 * need and would live well with "not supported".  So the address is given out, and a call comes back with "not supported" the way the library says such
 * things: HRESULT, NTSTATUS, an error code, or 0 with the last error set for everything that returns BOOL, a handle or a pointer. */

#define UNIMPL_HRESULT  0x80004001u      /* E_NOTIMPL */
#define UNIMPL_NTSTATUS 0xc0000002u      /* STATUS_NOT_IMPLEMENTED */
#define UNIMPL_SECURITY 0x80090302u      /* SEC_E_UNSUPPORTED_FUNCTION */
#define UNIMPL_CODE     120u             /* ERROR_CALL_NOT_IMPLEMENTED */

static int unimpl_starts( const char *s, const char *with )
{
    for (; *with; s++, with++)
    {
        char c = *s;
        if (c >= 'A' && c <= 'Z') c += 32;
        if (c != *with) return 0;
    }
    return 1;
}

/* dll as winebuild names it ("ole32.dll"), name = the function's or a small number; *last = what GetLastError says afterwards (0: leave it) */
static ULONG_PTR unimpl_answer( const char *dll, const char *name, ULONG *last )
{
    static const char *const hresult[] = { "ole32.", "oleaut32.", "olepro32.", "olethk32.", "oleacc.", "combase.", "coml2.", "comsvcs.", "propsys.", "urlmon.", "mshtml.", "ieframe.", "shcore.",
        "shdocvw.", "dxgi.", "d3d", "d2d1.", "dwrite.", "dwmapi.", "dcomp.", "dxva2.", "dxtrans.", "dx8vb.", "ddraw.", "dsound.", "dinput", "uxtheme.", "windowscodecs", "directmanipulation.",
        "mf", "evr.", "rtworkq.", "msdmo.", "quartz.", "qedit.", "wmvcore.", "wmasf.", "xaudio", "x3daudio", "xapofx", "hrtfapo.", "windows.", "wintypes.", "twinapi", "coremessaging.",
        "mscoree.", "mscorwks.", "fusion.", "diasymreader.", "taskschd.", "vssapi.", "wuau", "webservices.", "wsdapi.", "websocket.", "winbio.", "wldp.", "amsi.", "tbs.", "cldapi.", "wofutil.",
        "appxdeployment", "bcp47", "gameux.", "gamingtcui.", "uiautomationcore.", "ninput.", "hlink.", "usp10.", "mlang.", "msctf", "msftedit.", "itss.", "xmllite.", "msxml", "fltlib.",
        "wer.", "wpc.", "sti.", "wiaservc.", "slc.", "sppc.", "msdrm.", "drmclien.", "inetcomm.", "adsldpc.", "activeds.", "atl", "cryptxml.", "opcservices.", "prntvpt.", "xpsprint.",
        "xpssvcs.", "photometadata", "netcfgx.", "query.", "xolehlp.", "connect.", "dsuiext.", "mapi", "tapi32.", "winscard.", "chakra.", "inseng.", "mssign32.", "ncrypt.", 0 };
    static const char *const code[] = { "netapi32.", "netutils.", "srvcli.", "wkscli.", "samcli.", "logoncli.", "svrapi.", "iphlpapi.", "dnsapi.", "wlanapi.", "powrprof.", "mpr.", "mprapi.",
        "rasapi32.", "rtutils.", "tdh.", "pdh.", "credui.", "fwpuclnt.", "httpapi.", "dhcpcsvc", "ntdsapi.", "virtdisk.", "msi.", "clusapi.", "resutils.", "regapi.", "esent.", "loadperf.",
        "traffic.", "bluetoothapis.", "bthprops.", "irprops.", "feclient.", "t2embed.", 0 };
    /* functions of advapi32 / sechost / kernelbase that return their error */
    static const char *const code_name[] = { "event", "trace", "enabletrace", "controltrace", "starttrace", "stoptrace", "querytrace", "queryalltraces", "flushtrace", "updatetrace", "processtrace",
        "closetrace", "enumeratetrace", "openentrace", "perf", "getnamedsecurityinfo", "setnamedsecurityinfo", "getsecurityinfo", "setsecurityinfo", "treesetnamed", "treeresetnamed",
        "getexplicitentries", "geteffectiverights", "getauditedpermissions", "buildsecuritydescriptor", "lookupsecuritydescriptor", "getinheritancesource", 0 };
    int named = ((ULONG_PTR)name >> 16) != 0, i;

    *last = 0;
    if (named && unimpl_starts( name, "dll" ) && !unimpl_starts( name, "dllmain" )) return UNIMPL_HRESULT;       /* DllGetClassObject, DllRegisterServer ... */
    if (unimpl_starts( dll, "ntdll." ) || unimpl_starts( dll, "bcrypt" ) || unimpl_starts( dll, "samlib." ) || unimpl_starts( dll, "cryptdll." ) || unimpl_starts( dll, "kerberos." ) ||
        unimpl_starts( dll, "msv1_0." ) || unimpl_starts( dll, "ntoskrnl." ) || unimpl_starts( dll, "hal." ) || unimpl_starts( dll, "wow64" )) return UNIMPL_NTSTATUS;
    if (unimpl_starts( dll, "secur32." ) || unimpl_starts( dll, "sspicli." ) || unimpl_starts( dll, "schannel." )) return UNIMPL_SECURITY;
    if (unimpl_starts( dll, "rpcrt4." )) return named && (unimpl_starts( name, "ndr" ) || unimpl_starts( name, "mes" )) ? 0 : 1764;       /* RPC_S_CANNOT_SUPPORT */
    if (unimpl_starts( dll, "cfgmgr32." ) || (unimpl_starts( dll, "setupapi." ) && named && unimpl_starts( name, "cm_" ))) return 0x20;    /* CR_CALL_NOT_IMPLEMENTED */
    if (unimpl_starts( dll, "winmm." ) || unimpl_starts( dll, "msacm32." )) return 8;                              /* MMSYSERR_NOTSUPPORTED */
    if (unimpl_starts( dll, "odbc" )) return (ULONG_PTR)(LONG_PTR)-1;                                               /* SQL_ERROR */
    if (unimpl_starts( dll, "ws2_32." ) || unimpl_starts( dll, "mswsock." ) || unimpl_starts( dll, "wsock32." ))
    {
        *last = 10045;                                                                                             /* WSAEOPNOTSUPP */
        return (ULONG_PTR)(LONG_PTR)-1;
    }
    for (i = 0; hresult[i]; i++) if (unimpl_starts( dll, hresult[i] )) return UNIMPL_HRESULT;
    for (i = 0; code[i]; i++)
        if (unimpl_starts( dll, code[i] ))
        {
            if (named && (unimpl_starts( name, "open" ) || unimpl_starts( name, "create" ) || unimpl_starts( name, "bluetoothfind" ))) break;    /* a handle */
            return UNIMPL_CODE;
        }
    if (!code[i] && named && (unimpl_starts( dll, "advapi32." ) || unimpl_starts( dll, "sechost." ) || unimpl_starts( dll, "kernelbase." ) || unimpl_starts( dll, "kernel32." )))
    {
        if (unimpl_starts( name, "lsa" )) return UNIMPL_NTSTATUS;
        if (unimpl_starts( name, "reg" ) && !unimpl_starts( name, "register" )) return UNIMPL_CODE;
        for (i = 0; code_name[i]; i++) if (unimpl_starts( name, code_name[i] )) return UNIMPL_CODE;
    }
    *last = UNIMPL_CODE;
    return 0;
}
