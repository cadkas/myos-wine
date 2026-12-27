/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_winspool.c - the Unix side of winspool.drv (dlls/winspool.drv/cups.c).
 *
 * winspool.drv asks its Unix library which printers the host has (CUPS on Linux) and
 * adds each of them to the registry with the driver wineps.drv.  MyOS has the PDF
 * printer ("MyOS PDF": pages become a PDF file, wine/myospdf) and, since 2026-12-19,
 * its real printers: the USB printers the kernel finds (kernel/printer.c; named by their
 * IEEE 1284 device id like PRINT.EXE names them) and the network printers remembered in
 * C:\MYOS\PRINTERS.CFG ("printer|NAME|HOST[:PORT]", written by print /add).  For those
 * the same driver makes the PDF and hands it to C:\MYOS\BIN\PRINT.EXE /name:"NAME".
 * No PPD exists; winspool then falls back to its built-in generic one, which our driver
 * never reads.
 *
 * The 64-bit table; the 32-bit winspool.drv is answered by ntdll_myos_wow64_unix.c
 * (winspool_call) from the same list. */
#include "ntdll_myos_helpers.h"
#include <stddef.h>
#include <stdint.h>

#define WSP_STATUS_SUCCESS          ((NTSTATUS)0x00000000)
#define WSP_STATUS_BUFFER_OVERFLOW  ((NTSTATUS)0x80000005)
#define WSP_STATUS_NOT_IMPLEMENTED  ((NTSTATUS)0xC0000002)
#define WSP_STATUS_NOT_SUPPORTED    ((NTSTATUS)0xC00000BB)

/* dlls/winspool.drv/wspool.h */
struct wsp_printer_info { WCHAR *name; WCHAR *comment; WCHAR *location; BOOL is_default; };
struct wsp_enum_printers_params { struct wsp_printer_info *printers; unsigned int *size; unsigned int *num; };
struct wsp_get_ppd_params { const WCHAR *printer; const WCHAR *ppd; };

static const WCHAR wsp_name[] = { 'M','y','O','S',' ','P','D','F',0 };
static const WCHAR wsp_comment[] = { 'P','r','i','n','t','s',' ','i','n','t','o',' ','a',' ','P','D','F',' ','f','i','l','e',0 };

static NTSTATUS wsp_process_attach(void *args)
{
    (void)args;
    return WSP_STATUS_SUCCESS;
}

/* ---- the real printers ---- */
#define WSP_MAX_REAL 12
static char wsp_real[WSP_MAX_REAL][128];        /* names, Latin-1 */
static char wsp_real_how[WSP_MAX_REAL];         /* 'u' USB, 'n' network */
static int wsp_nreal;

/* the value of a device id field ("DES:...;") */
static int wsp_id_field(const char *id, const char *key, const char *key2, char *out, int cap)
{
    const char *p = id;
    out[0] = 0;
    while (*p)
    {
        const char *e = p, *c;
        int kl, k1 = 0, k2 = 0;
        while (*e && *e != ';') e++;
        for (c = p; c < e && *c != ':'; c++) ;
        kl = (int)(c - p);
        while (key[k1]) k1++;
        while (key2 && key2[k2]) k2++;
        if (c < e && ((kl == k1 && !memcmp(p, key, kl)) || (key2 && kl == k2 && !memcmp(p, key2, kl))))
        {
            int n = (int)(e - c - 1);
            if (n > cap - 1) n = cap - 1;
            memcpy(out, c + 1, n); out[n] = 0;
            return n > 0;
        }
        p = *e ? e + 1 : e;
    }
    return 0;
}
static void wsp_collect(void)
{
    static myos_printer_info_t pi;
    static char cfg[4096];
    int fd, n;
    wsp_nreal = 0;
    for (uint32_t i = 0; i < 8 && wsp_nreal < WSP_MAX_REAL; i++)       /* USB */
    {
        char *nm = wsp_real[wsp_nreal];
        if (myos_printer_ctl(MYOS_PRN_INFO, i, &pi, sizeof(pi)) != 0) break;
        if (!wsp_id_field(pi.device_id, "DES", "DESCRIPTION", nm, 128))
        {
            char mdl[100];
            int k = 0;
            wsp_id_field(pi.device_id, "MFG", "MANUFACTURER", nm, 60);
            wsp_id_field(pi.device_id, "MDL", "MODEL", mdl, sizeof(mdl));
            while (nm[k]) k++;
            if (k && mdl[0]) nm[k++] = ' ';
            for (int j = 0; mdl[j] && k < 127; j++) nm[k++] = mdl[j];
            nm[k] = 0;
            if (!k) memcpy(nm, "USB printer", 12);
        }
        wsp_real_how[wsp_nreal++] = 'u';
    }
    if ((fd = myos_fopen("C:\\MYOS\\PRINTERS.CFG", FMODE_READ)) < 0) return;
    n = myos_fread(fd, (uint8_t *)cfg, sizeof(cfg) - 1);
    myos_fclose(fd);
    if (n <= 0) return;
    cfg[n] = 0;
    for (char *p = cfg; *p && wsp_nreal < WSP_MAX_REAL; )
    {
        char *e = p;
        while (*e && *e != '\n' && *e != '\r') e++;
        if (e - p > 9 && !memcmp(p, "printer|", 8))
        {
            char *a = p + 8, *b = a;
            while (b < e && *b != '|') b++;
            if (b > a && b < e)
            {
                int l = (int)(b - a);
                if (l > 127) l = 127;
                memcpy(wsp_real[wsp_nreal], a, l); wsp_real[wsp_nreal][l] = 0;
                wsp_real_how[wsp_nreal++] = 'n';
            }
        }
        while (*e == '\n' || *e == '\r') e++;
        p = e;
    }
}

/* for the 32-bit winspool (ntdll_myos_wow64_unix.c): the real printers' names; kind 'u' USB / 'n' network */
int ntdll_winspool_real_printers(const char **names, char *kinds, int max)
{
    int n;
    wsp_collect();
    n = wsp_nreal < max ? wsp_nreal : max;
    for (int i = 0; i < n; i++) { names[i] = wsp_real[i]; kinds[i] = wsp_real_how[i]; }
    return n;
}

static NTSTATUS wsp_enum_printers(void *args)
{
    static const WCHAR usb_comment[] = { 'U','S','B',0 }, net_comment[] = { 'N','e','t','w','o','r','k',0 };
    const struct wsp_enum_printers_params *params = args;
    unsigned int needed, count;
    struct wsp_printer_info *info = params->printers;
    WCHAR *ptr;

    wsp_collect();
    count = 1 + (unsigned int)wsp_nreal;
    needed = count * sizeof(struct wsp_printer_info) + sizeof(wsp_name) + sizeof(wsp_comment);
    for (int i = 0; i < wsp_nreal; i++)
    {
        unsigned int l = 0;
        while (wsp_real[i][l]) l++;
        needed += (l + 1) * sizeof(WCHAR) + sizeof(net_comment);
    }
    *params->num = count;
    if (needed > *params->size || !info)
    {
        *params->size = needed;
        return WSP_STATUS_BUFFER_OVERFLOW;
    }
    ptr = (WCHAR *)(info + count);
    info[0].name = ptr;
    memcpy(ptr, wsp_name, sizeof(wsp_name));
    ptr += sizeof(wsp_name) / sizeof(WCHAR);
    info[0].comment = ptr;
    memcpy(ptr, wsp_comment, sizeof(wsp_comment));
    ptr += sizeof(wsp_comment) / sizeof(WCHAR);
    info[0].location = NULL;
    info[0].is_default = TRUE;                  /* the PDF printer stays the default: nothing lands on paper by accident */
    for (int i = 0; i < wsp_nreal; i++)
    {
        const WCHAR *c = wsp_real_how[i] == 'u' ? usb_comment : net_comment;
        info[1 + i].name = ptr;
        for (int k = 0; wsp_real[i][k]; k++) *ptr++ = (unsigned char)wsp_real[i][k];
        *ptr++ = 0;
        info[1 + i].comment = ptr;
        for (int k = 0; c[k]; k++) *ptr++ = c[k];
        *ptr++ = 0;
        info[1 + i].location = NULL;
        info[1 + i].is_default = FALSE;
    }
    return WSP_STATUS_SUCCESS;
}

static NTSTATUS wsp_get_default_page_size(void *args)
{
    (void)args;
    return WSP_STATUS_NOT_IMPLEMENTED;
}

static NTSTATUS wsp_get_ppd(void *args)
{
    const struct wsp_get_ppd_params *params = args;
    return params->printer ? WSP_STATUS_NOT_SUPPORTED : WSP_STATUS_SUCCESS;
}

extern void *RtlFindExportedRoutineByName(void *module, const char *name);
typedef NTSTATUS (*wsp_unix_fn)(void *args);
static const wsp_unix_fn wsp_unix_funcs[4] =
{
    wsp_process_attach,
    wsp_enum_printers,
    wsp_get_default_page_size,
    wsp_get_ppd,
};

void *ntdll_winspool_unix_handle(void)
{
    return (void *)wsp_unix_funcs;
}

/* winspool.drv and nothing else exports these two (spoolss.dll has neither) */
int ntdll_winspool_module_is_winspool(void *module)
{
    return module && RtlFindExportedRoutineByName(module, "StartDocDlgW") &&
           RtlFindExportedRoutineByName(module, "DocumentPropertiesW");
}
