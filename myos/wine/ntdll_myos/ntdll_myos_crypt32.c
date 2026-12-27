/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/*
 * ntdll_myos_crypt32.c — Unix-side backend of Wine's crypt32.dll.
 *
 * crypt32 (PE) asks its unix library for the host's trusted root
 * certificates (enum_root_certs, one DER certificate per call) and for a
 * native keychain store (macOS only).  On MyOS the root store is a PEM
 * bundle shipped on the disk image:
 *
 *     C:\WINDOWS\SYSTEM32\CACERTS.PEM   (Mozilla CA bundle, PEM)
 *
 * Without this, every TLS certificate chain ends in an "untrusted root" and
 * wininet/winhttp refuse HTTPS connections (ERROR_INTERNET_INVALID_CA).
 */
#include "ntdll_myos_helpers.h"
#include <stddef.h>
#include <stdint.h>


extern int __attribute__((cdecl)) _vsnprintf(char *str, size_t len, const char *format, __builtin_va_list args);
/* Serial-visible logging (DbgPrint is filtered unless MYOS_WINE_DEBUG is on). */
static void c32_log(const char *fmt, ...)
{
    char buf[256];
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    _vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
    __builtin_va_end(ap);
    buf[sizeof(buf) - 1] = 0;
    myos_print(buf);
}

extern void * __attribute__((stdcall)) RtlFindExportedRoutineByName(void *ImageBase, const char *Name);

#define C32_STATUS_SUCCESS          0
#define C32_STATUS_NOT_SUPPORTED    ((NTSTATUS)0xC00000BBL)
#define C32_STATUS_NO_MORE_ENTRIES  ((NTSTATUS)0x8000001AL)
#define C32_STATUS_NOT_IMPLEMENTED  ((NTSTATUS)0xC0000002L)

#define CACERTS_PATH "C:\\WINDOWS\\SYSTEM32\\CACERTS.PEM"
#define MYOS_FMODE_READ 0
#define MYOS_FSEEK_SET  0
#define MYOS_FSEEK_END  2
#define CERT_MAX_DER 16384

struct enum_root_certs_params {
    void *buffer;
    uint32_t size;
    uint32_t *needed;
};

enum crypt32_unix_funcs {
    unix_process_attach,
    unix_process_detach,
    unix_open_cert_store,
    unix_import_store_key,
    unix_import_store_cert,
    unix_close_cert_store,
    unix_enum_root_certs,
    unix_export_cert_store,
    unix_funcs_count,
};

/* ------------------------------------------------------------------------ */

static unsigned char *pem_data;
static uint32_t pem_size;
static uint32_t pem_pos;
static int pem_loaded;          /* attempted to load */
static unsigned char cur_der[CERT_MAX_DER];
static uint32_t cur_der_len;    /* 0 = no certificate pending delivery */
static uint32_t cert_count;

static int load_bundle(void)
{
    int fd, size, total = 0;

    pem_loaded = 1;
    fd = myos_fopen(CACERTS_PATH, MYOS_FMODE_READ);
    if (fd < 0) {
        c32_log("[CRYPT32] root store %s not found: HTTPS chains will be untrusted\n", CACERTS_PATH);
        return -1;
    }
    if (myos_fseek(fd, 0, MYOS_FSEEK_END) < 0) { myos_fclose(fd); return -1; }
    size = myos_ftell(fd);
    if (size <= 0 || myos_fseek(fd, 0, MYOS_FSEEK_SET) < 0) { myos_fclose(fd); return -1; }
    pem_data = (unsigned char *)myos_alloc((unsigned int)size);
    if (!pem_data) { myos_fclose(fd); return -1; }
    while (total < size) {
        int n = myos_fread(fd, pem_data + total, (unsigned int)(size - total));
        if (n <= 0) break;
        total += n;
    }
    myos_fclose(fd);
    pem_size = (uint32_t)total;
    pem_pos = 0;
    return 0;
}

static int b64_val(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static int starts_with(const unsigned char *p, uint32_t avail, const char *s)
{
    uint32_t i = 0;
    while (s[i]) { if (i >= avail || p[i] != (unsigned char)s[i]) return 0; i++; }
    return 1;
}

/* Decode the next "-----BEGIN CERTIFICATE-----" block after pem_pos into
 * cur_der.  Returns 1 when a certificate was decoded, 0 at end of bundle. */
static int next_cert(void)
{
    static const char begin[] = "-----BEGIN CERTIFICATE-----";
    static const char end[]   = "-----END CERTIFICATE-----";

    while (pem_pos < pem_size) {
        uint32_t p = pem_pos;
        uint32_t acc = 0; int nbits = 0; uint32_t out = 0; int bad = 0;

        /* find BEGIN */
        while (p < pem_size && !starts_with(pem_data + p, pem_size - p, begin)) p++;
        if (p >= pem_size) { pem_pos = pem_size; return 0; }
        p += (uint32_t)sizeof(begin) - 1;

        /* base64 body up to END */
        while (p < pem_size && !starts_with(pem_data + p, pem_size - p, end)) {
            unsigned char c = pem_data[p++];
            int v;
            if (c == '\n' || c == '\r' || c == ' ' || c == '\t' || c == '=') continue;
            v = b64_val(c);
            if (v < 0) { bad = 1; continue; }
            acc = (acc << 6) | (uint32_t)v;
            nbits += 6;
            if (nbits >= 8) {
                nbits -= 8;
                if (out < CERT_MAX_DER) cur_der[out] = (unsigned char)((acc >> nbits) & 0xFF);
                out++;
            }
        }
        if (p < pem_size) p += (uint32_t)sizeof(end) - 1;
        pem_pos = p;

        if (!bad && out > 0 && out <= CERT_MAX_DER && cur_der[0] == 0x30) {
            cur_der_len = out;
            return 1;
        }
        c32_log("[CRYPT32] skipping malformed PEM block (%u bytes)\n", (unsigned)out);
    }
    return 0;
}

/* ------------------------------------------------------------------------ */

static NTSTATUS c32_process_attach(void *args) { (void)args; return C32_STATUS_SUCCESS; }
static NTSTATUS c32_process_detach(void *args) { (void)args; return C32_STATUS_SUCCESS; }
static NTSTATUS c32_open_cert_store(void *args) { (void)args; return C32_STATUS_NOT_SUPPORTED; }
static NTSTATUS c32_import_store_key(void *args) { (void)args; return C32_STATUS_NOT_SUPPORTED; }
static NTSTATUS c32_import_store_cert(void *args) { (void)args; return C32_STATUS_NOT_SUPPORTED; }
static NTSTATUS c32_close_cert_store(void *args) { (void)args; return C32_STATUS_NOT_SUPPORTED; }
static NTSTATUS c32_export_cert_store(void *args) { (void)args; return C32_STATUS_NOT_SUPPORTED; }

/* Same contract as Wine's unixlib.c enum_root_certs(): report the size of the
 * next certificate in *needed; copy it and advance only when it fits. */
static NTSTATUS c32_enum_root_certs(void *args)
{
    struct enum_root_certs_params *p = args;

    if (!pem_loaded) {
        if (load_bundle() < 0) return C32_STATUS_NO_MORE_ENTRIES;
    }
    if (!pem_data) return C32_STATUS_NO_MORE_ENTRIES;

    if (!cur_der_len && !next_cert()) {
        c32_log("[CRYPT32] root store loaded: %u certificates\n", (unsigned)cert_count);
        myos_free(pem_data);
        pem_data = NULL;
        return C32_STATUS_NO_MORE_ENTRIES;
    }

    *p->needed = cur_der_len;
    if (cur_der_len <= p->size && p->buffer) {
        memcpy(p->buffer, cur_der, cur_der_len);
        cur_der_len = 0;
        cert_count++;
    }
    return C32_STATUS_SUCCESS;
}

/* ------------------------------------------------------------------------ */

typedef NTSTATUS (*c32_unix_fn)(void *args);

static const c32_unix_fn c32_unix_funcs[unix_funcs_count] = {
    c32_process_attach,
    c32_process_detach,
    c32_open_cert_store,
    c32_import_store_key,
    c32_import_store_cert,
    c32_close_cert_store,
    c32_enum_root_certs,
    c32_export_cert_store,
};

void *ntdll_crypt32_unix_handle(void)
{
    return (void *)c32_unix_funcs;
}

int ntdll_crypt32_module_is_crypt32(void *module)
{
    return module && RtlFindExportedRoutineByName(module, "CertOpenStore") &&
           RtlFindExportedRoutineByName(module, "CryptProtectData");
}

NTSTATUS ntdll_crypt32_unix_call(unsigned int code, void *args)
{
    if (code >= unix_funcs_count) return C32_STATUS_NOT_IMPLEMENTED;
    return c32_unix_funcs[code](args);
}
