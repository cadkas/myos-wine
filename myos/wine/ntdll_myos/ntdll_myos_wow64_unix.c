/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/*
 * WoW64: Unix library calls of 32-bit Wine DLLs.
 *
 * A Wine DLL with a "Unix library" (ws2_32, bcrypt, ...) passes a parameter
 * structure to __wine_unix_call.  The MyOS replacements of those libraries
 * (ntdll_myos_afd.c, ...) take the 64-bit layout; a 32-bit DLL passes the
 * same structure with 32-bit pointers.  This file holds the conversions,
 * modelled on the wow64 thunks in Wine's own Unix libraries
 * (dlls/ws2_32/unixlib.c).
 *
 * A 32-bit DLL asks for its library with MemoryWineLoadUnixLibWow64
 * (ntdll_myos_virtual.c -> ntdll_wow64_unixlib_for_module); the handle it
 * gets is one of the markers below and the dispatcher (ntdll_myos_clib.c)
 * hands such calls to ntdll_wow64_unix_call.
 *
 * Done: ws2_32 (name resolution), crypt32 (certificate stores), secur32
 * (schannel = TLS), bcrypt (public keys), dwrite (glyphs), winemyos.drv
 * (audio: mmdevapi loads it by name; the thunks live in the 64-bit driver,
 * winemyos_drv/winemyos_wow64.h, and ntdll_myos_virtual.c hands out its
 * __wine_unix_call_wow64_funcs table).
 */

#if defined(MYOS_HAS_WOW64)

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "myos.h"

typedef int32_t NTSTATUS;
typedef uint32_t PTR32;
#define STATUS_SUCCESS            ((NTSTATUS)0)
#define STATUS_NOT_IMPLEMENTED    ((NTSTATUS)0xC0000002)
#define STATUS_DLL_NOT_FOUND      ((NTSTATUS)0xC0000135)
#define ERROR_INSUFFICIENT_BUFFER 122
#define WSAENOBUFS                10055

extern void *RtlFindExportedRoutineByName(void *module, const char *name);

/* ---- ws2_32 ---- */

extern int ntdll_afd_module_is_ws2_32(void *module);
extern NTSTATUS ntdll_afd_unix_call(unsigned int code, void *args);

struct ws_addrinfo
{
    int                 ai_flags, ai_family, ai_socktype, ai_protocol;
    size_t              ai_addrlen;
    char               *ai_canonname;
    void               *ai_addr;
    struct ws_addrinfo *ai_next;
};
struct ws_addrinfo32
{
    int      ai_flags, ai_family, ai_socktype, ai_protocol;
    uint32_t ai_addrlen;
    PTR32    ai_canonname, ai_addr, ai_next;
};
struct ws_hostent
{
    char  *h_name;
    char **h_aliases;
    short  h_addrtype, h_length;
    char **h_addr_list;
};
struct ws_hostent32
{
    PTR32 h_name, h_aliases;
    short h_addrtype, h_length;
    PTR32 h_addr_list;
};

static NTSTATUS put_addrinfo32(const struct ws_addrinfo *info, struct ws_addrinfo32 *info32, unsigned int *size)
{
    struct ws_addrinfo32 *dst = info32, *prev = NULL;
    const struct ws_addrinfo *src;
    unsigned int needed = 0;

    for (src = info; src; src = src->ai_next)
    {
        needed += sizeof(*dst) + (unsigned int)src->ai_addrlen;
        if (src->ai_canonname) needed += (unsigned int)strlen(src->ai_canonname) + 1;
    }
    if (*size < needed)
    {
        *size = needed;
        return ERROR_INSUFFICIENT_BUFFER;
    }
    memset(info32, 0, needed);
    for (src = info; src; src = src->ai_next)
    {
        char *next = (char *)(dst + 1);

        dst->ai_flags    = src->ai_flags;
        dst->ai_family   = src->ai_family;
        dst->ai_socktype = src->ai_socktype;
        dst->ai_protocol = src->ai_protocol;
        if (src->ai_canonname)
        {
            dst->ai_canonname = (PTR32)(uintptr_t)next;
            strcpy(next, src->ai_canonname);
            next += strlen(next) + 1;
        }
        dst->ai_addrlen = (uint32_t)src->ai_addrlen;
        dst->ai_addr = (PTR32)(uintptr_t)next;
        memcpy(next, src->ai_addr, dst->ai_addrlen);
        next += dst->ai_addrlen;
        if (prev) prev->ai_next = (PTR32)(uintptr_t)dst;
        prev = dst;
        dst = (struct ws_addrinfo32 *)next;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS put_hostent32(const struct ws_hostent *host, struct ws_hostent32 *host32, unsigned int *size)
{
    unsigned int needed = sizeof(*host32), alias_count, addr_count, i;
    uint32_t *aliases, *addr_list;
    char *p;

    needed += (unsigned int)strlen(host->h_name) + 1;
    for (alias_count = 0; host->h_aliases && host->h_aliases[alias_count]; alias_count++)
        needed += sizeof(uint32_t) + (unsigned int)strlen(host->h_aliases[alias_count]) + 1;
    needed += sizeof(uint32_t);
    for (addr_count = 0; host->h_addr_list && host->h_addr_list[addr_count]; addr_count++)
        needed += sizeof(uint32_t) + (unsigned int)host->h_length;
    needed += sizeof(uint32_t);
    if (*size < needed)
    {
        *size = needed;
        return ERROR_INSUFFICIENT_BUFFER;
    }
    memset(host32, 0, needed);
    host32->h_addrtype = host->h_addrtype;
    host32->h_length = host->h_length;
    aliases = (uint32_t *)(host32 + 1);
    addr_list = aliases + alias_count + 1;
    p = (char *)(addr_list + addr_count + 1);
    host32->h_aliases = (PTR32)(uintptr_t)aliases;
    host32->h_addr_list = (PTR32)(uintptr_t)addr_list;
    for (i = 0; i < addr_count; i++)
    {
        addr_list[i] = (PTR32)(uintptr_t)p;
        memcpy(p, host->h_addr_list[i], (size_t)host->h_length);
        p += host->h_length;
    }
    for (i = 0; i < alias_count; i++)
    {
        size_t len = strlen(host->h_aliases[i]) + 1;
        aliases[i] = (PTR32)(uintptr_t)p;
        memcpy(p, host->h_aliases[i], len);
        p += len;
    }
    host32->h_name = (PTR32)(uintptr_t)p;
    strcpy(p, host->h_name);
    return STATUS_SUCCESS;
}

static NTSTATUS ws2_32_call(unsigned int code, void *args)
{
    switch (code)
    {
    case 0:  /* getaddrinfo */
    {
        const struct { PTR32 node, service, hints, info, size; } *p32 = args;
        struct { const char *node, *service; const struct ws_addrinfo *hints; struct ws_addrinfo *info; unsigned int *size; } params;
        struct ws_addrinfo hints;
        unsigned int *size32 = (unsigned int *)(uintptr_t)p32->size;
        unsigned int native_size = *size32 * 2 + 256;   /* the same list is larger with 64-bit pointers */
        NTSTATUS status;

        params.node = (const char *)(uintptr_t)p32->node;
        params.service = (const char *)(uintptr_t)p32->service;
        params.hints = NULL;
        params.size = &native_size;
        if (p32->hints)
        {
            const struct ws_addrinfo32 *h32 = (const struct ws_addrinfo32 *)(uintptr_t)p32->hints;
            memset(&hints, 0, sizeof(hints));
            hints.ai_flags = h32->ai_flags;
            hints.ai_family = h32->ai_family;
            hints.ai_socktype = h32->ai_socktype;
            hints.ai_protocol = h32->ai_protocol;
            params.hints = &hints;
        }
        if (!(params.info = myos_alloc(native_size))) return WSAENOBUFS;
        status = ntdll_afd_unix_call(code, &params);
        if (!status) status = put_addrinfo32(params.info, (struct ws_addrinfo32 *)(uintptr_t)p32->info, size32);
        else if (status == ERROR_INSUFFICIENT_BUFFER) *size32 = native_size;
        myos_free(params.info);
        return status;
    }
    case 1:  /* gethostbyaddr */
    {
        const struct { PTR32 addr; int len, family; PTR32 host, size; } *p32 = args;
        struct { const void *addr; int len, family; struct ws_hostent *host; unsigned int *size; } params;
        unsigned int *size32 = (unsigned int *)(uintptr_t)p32->size;
        unsigned int native_size = *size32 * 2 + 256;
        NTSTATUS status;

        params.addr = (const void *)(uintptr_t)p32->addr;
        params.len = p32->len;
        params.family = p32->family;
        params.size = &native_size;
        if (!(params.host = myos_alloc(native_size))) return WSAENOBUFS;
        status = ntdll_afd_unix_call(code, &params);
        if (!status) status = put_hostent32(params.host, (struct ws_hostent32 *)(uintptr_t)p32->host, size32);
        else if (status == ERROR_INSUFFICIENT_BUFFER) *size32 = native_size;
        myos_free(params.host);
        return status;
    }
    case 2:  /* gethostbyname */
    {
        const struct { PTR32 name, host, size; } *p32 = args;
        struct { const char *name; struct ws_hostent *host; unsigned int *size; } params;
        unsigned int *size32 = (unsigned int *)(uintptr_t)p32->size;
        unsigned int native_size = *size32 * 2 + 256;
        NTSTATUS status;

        params.name = (const char *)(uintptr_t)p32->name;
        params.size = &native_size;
        if (!(params.host = myos_alloc(native_size))) return WSAENOBUFS;
        status = ntdll_afd_unix_call(code, &params);
        if (!status) status = put_hostent32(params.host, (struct ws_hostent32 *)(uintptr_t)p32->host, size32);
        else if (status == ERROR_INSUFFICIENT_BUFFER) *size32 = native_size;
        myos_free(params.host);
        return status;
    }
    case 3:  /* gethostname */
    {
        const struct { PTR32 name; unsigned int size; } *p32 = args;
        struct { char *name; unsigned int size; } params = { (char *)(uintptr_t)p32->name, p32->size };
        return ntdll_afd_unix_call(code, &params);
    }
    case 4:  /* getnameinfo */
    {
        const struct { PTR32 addr; int addr_len; PTR32 host; uint32_t host_len; PTR32 serv; uint32_t serv_len; unsigned int flags; } *p32 = args;
        struct { const void *addr; int addr_len; char *host; uint32_t host_len; char *serv; uint32_t serv_len; int flags; } params =
            { (const void *)(uintptr_t)p32->addr, p32->addr_len, (char *)(uintptr_t)p32->host, p32->host_len,
              (char *)(uintptr_t)p32->serv, p32->serv_len, (int)p32->flags };
        return ntdll_afd_unix_call(code, &params);
    }
    }
    return STATUS_NOT_IMPLEMENTED;
}

/* ---- crypt32 (dlls/crypt32/unixlib.c) ---- */

extern int ntdll_crypt32_module_is_crypt32(void *module);
extern NTSTATUS ntdll_crypt32_unix_call(unsigned int code, void *args);

static NTSTATUS crypt32_call(unsigned int code, void *args)
{
    switch (code)
    {
    case 0:  /* process_attach */
    case 1:  /* process_detach */
        return ntdll_crypt32_unix_call(code, args);
    case 2:  /* open_cert_store */
    {
        const struct { PTR32 pfx, password, data_ret, key_count_ret; } *p32 = args;
        const struct { uint32_t cbData; PTR32 pbData; } *pfx32 = (const void *)(uintptr_t)p32->pfx;
        struct { uint32_t cbData; uint8_t *pbData; } pfx = { pfx32->cbData, (uint8_t *)(uintptr_t)pfx32->pbData };
        struct { void *pfx; const uint16_t *password; uint64_t *data_ret; unsigned int *key_count_ret; } params =
            { &pfx, (const uint16_t *)(uintptr_t)p32->password, (uint64_t *)(uintptr_t)p32->data_ret,
              (unsigned int *)(uintptr_t)p32->key_count_ret };
        return ntdll_crypt32_unix_call(code, &params);
    }
    case 3:  /* import_store_key */
    {
        const struct { uint64_t data; PTR32 buf, buf_size; } *p32 = args;
        struct { uint64_t data; void *buf; uint32_t *buf_size; } params =
            { p32->data, (void *)(uintptr_t)p32->buf, (uint32_t *)(uintptr_t)p32->buf_size };
        return ntdll_crypt32_unix_call(code, &params);
    }
    case 4:  /* import_store_cert */
    {
        const struct { uint64_t data; unsigned int index; PTR32 buf, buf_size; } *p32 = args;
        struct { uint64_t data; unsigned int index; void *buf; uint32_t *buf_size; } params =
            { p32->data, p32->index, (void *)(uintptr_t)p32->buf, (uint32_t *)(uintptr_t)p32->buf_size };
        return ntdll_crypt32_unix_call(code, &params);
    }
    case 5:  /* close_cert_store: one 64-bit value */
        return ntdll_crypt32_unix_call(code, args);
    case 6:  /* enum_root_certs */
    {
        const struct { PTR32 buffer; uint32_t size; PTR32 needed; } *p32 = args;
        struct { void *buffer; uint32_t size; uint32_t *needed; } params =
            { (void *)(uintptr_t)p32->buffer, p32->size, (uint32_t *)(uintptr_t)p32->needed };
        return ntdll_crypt32_unix_call(code, &params);
    }
    case 7:  /* export_cert_store */
    {
        const struct { PTR32 cert_data; uint32_t cert_size; PTR32 key_blob; uint32_t key_blob_size; PTR32 password, pfx_data, pfx_size; } *p32 = args;
        struct { const uint8_t *cert_data; uint32_t cert_size; const uint8_t *key_blob; uint32_t key_blob_size;
                 const uint16_t *password; uint8_t *pfx_data; uint32_t *pfx_size; } params =
            { (const uint8_t *)(uintptr_t)p32->cert_data, p32->cert_size, (const uint8_t *)(uintptr_t)p32->key_blob,
              p32->key_blob_size, (const uint16_t *)(uintptr_t)p32->password, (uint8_t *)(uintptr_t)p32->pfx_data,
              (uint32_t *)(uintptr_t)p32->pfx_size };
        return ntdll_crypt32_unix_call(code, &params);
    }
    }
    return STATUS_NOT_IMPLEMENTED;
}

/* ---- secur32 / schannel (dlls/secur32/schannel_gnutls.c, wow64_schan_*) ---- */

extern int ntdll_schannel_module_is_secur32(void *module);
extern NTSTATUS ntdll_schannel_unix_call(unsigned int code, void *args);

struct sec_buffer32 { uint32_t cbBuffer, BufferType; PTR32 pvBuffer; };
struct sec_buffer_desc32 { uint32_t ulVersion, cBuffers; PTR32 pBuffers; };
struct sec_buffer64 { uint32_t cbBuffer, BufferType; void *pvBuffer; };
struct sec_buffer_desc64 { uint32_t ulVersion, cBuffers; struct sec_buffer64 *pBuffers; };
#define SCHAN_MAX_BUFFERS 8

/* the buffer descriptor of a 32-bit caller as a 64-bit one (bufs: SCHAN_MAX_BUFFERS entries) */
static struct sec_buffer_desc64 *schan_desc_in(PTR32 ptr, struct sec_buffer_desc64 *desc, struct sec_buffer64 *bufs)
{
    const struct sec_buffer_desc32 *d32 = (const void *)(uintptr_t)ptr;
    const struct sec_buffer32 *b32;
    if (!ptr) return NULL;
    b32 = (const void *)(uintptr_t)d32->pBuffers;
    desc->ulVersion = d32->ulVersion;
    desc->cBuffers = d32->cBuffers > SCHAN_MAX_BUFFERS ? SCHAN_MAX_BUFFERS : d32->cBuffers;
    desc->pBuffers = bufs;
    for (unsigned int i = 0; i < desc->cBuffers; i++)
    {
        bufs[i].cbBuffer = b32[i].cbBuffer;
        bufs[i].BufferType = b32[i].BufferType;
        bufs[i].pvBuffer = (void *)(uintptr_t)b32[i].pvBuffer;
    }
    return desc;
}

static NTSTATUS secur32_call(unsigned int code, void *args)
{
    switch (code)
    {
    case 2:  /* allocate_certificate_credentials */
    {
        const struct { PTR32 c; uint32_t cert_encoding, cert_size; PTR32 cert_blob; uint32_t key_size; PTR32 key_blob; } *p32 = args;
        struct { void *c; uint32_t cert_encoding, cert_size; unsigned char *cert_blob; uint32_t key_size; unsigned char *key_blob; } params =
            { (void *)(uintptr_t)p32->c, p32->cert_encoding, p32->cert_size, (unsigned char *)(uintptr_t)p32->cert_blob,
              p32->key_size, (unsigned char *)(uintptr_t)p32->key_blob };
        return ntdll_schannel_unix_call(code, &params);
    }
    case 3:  /* create_session */
    {
        const struct { PTR32 cred, session; } *p32 = args;
        struct { void *cred; uint64_t *session; } params = { (void *)(uintptr_t)p32->cred, (uint64_t *)(uintptr_t)p32->session };
        return ntdll_schannel_unix_call(code, &params);
    }
    case 5:  /* free_certificate_credentials */
    {
        const struct { PTR32 c; } *p32 = args;
        struct { void *c; } params = { (void *)(uintptr_t)p32->c };
        return ntdll_schannel_unix_call(code, &params);
    }
    case 6:  /* get_application_protocol */
    case 7:  /* get_cipher_info */
    case 8:  /* get_connection_info */
    case 20: /* set_session_target */
    {
        const struct { uint64_t session; PTR32 ptr; } *p32 = args;
        struct { uint64_t session; void *ptr; } params = { p32->session, (void *)(uintptr_t)p32->ptr };
        return ntdll_schannel_unix_call(code, &params);
    }
    case 13: /* get_session_peer_certificate */
    {
        const struct { uint64_t session; PTR32 buffer, bufsize, retcount; } *p32 = args;
        struct { uint64_t session; unsigned char *buffer; uint32_t *bufsize, *retcount; } params =
            { p32->session, (unsigned char *)(uintptr_t)p32->buffer, (uint32_t *)(uintptr_t)p32->bufsize,
              (uint32_t *)(uintptr_t)p32->retcount };
        return ntdll_schannel_unix_call(code, &params);
    }
    case 14: /* get_unique_channel_binding */
    {
        const struct { uint64_t session; PTR32 buffer, bufsize; } *p32 = args;
        struct { uint64_t session; void *buffer; uint32_t *bufsize; } params =
            { p32->session, (void *)(uintptr_t)p32->buffer, (uint32_t *)(uintptr_t)p32->bufsize };
        return ntdll_schannel_unix_call(code, &params);
    }
    case 15: /* handshake */
    {
        const struct { uint64_t session; PTR32 input; uint32_t input_size; PTR32 output, input_offset, output_buffer_idx, output_offset;
                       int control_token; unsigned int alert_type, alert_number; } *p32 = args;
        struct sec_buffer64 in_bufs[SCHAN_MAX_BUFFERS], out_bufs[SCHAN_MAX_BUFFERS];
        struct sec_buffer_desc64 in, out;
        struct { uint64_t session; struct sec_buffer_desc64 *input; uint32_t input_size; struct sec_buffer_desc64 *output;
                 uint32_t *input_offset; int *output_buffer_idx; uint32_t *output_offset;
                 int control_token; unsigned int alert_type, alert_number; } params =
            { p32->session, schan_desc_in(p32->input, &in, in_bufs), p32->input_size, schan_desc_in(p32->output, &out, out_bufs),
              (uint32_t *)(uintptr_t)p32->input_offset, (int *)(uintptr_t)p32->output_buffer_idx,
              (uint32_t *)(uintptr_t)p32->output_offset, p32->control_token, p32->alert_type, p32->alert_number };
        return ntdll_schannel_unix_call(code, &params);
    }
    case 16: /* recv */
    {
        const struct { uint64_t session; PTR32 input; uint32_t input_size; PTR32 buffer, length; } *p32 = args;
        struct sec_buffer64 bufs[SCHAN_MAX_BUFFERS];
        struct sec_buffer_desc64 in;
        struct { uint64_t session; struct sec_buffer_desc64 *input; uint32_t input_size; void *buffer; uint32_t *length; } params =
            { p32->session, schan_desc_in(p32->input, &in, bufs), p32->input_size, (void *)(uintptr_t)p32->buffer,
              (uint32_t *)(uintptr_t)p32->length };
        return ntdll_schannel_unix_call(code, &params);
    }
    case 17: /* send */
    {
        const struct { uint64_t session; PTR32 output, buffer; uint32_t length; PTR32 output_buffer_idx, output_offset; } *p32 = args;
        struct sec_buffer64 bufs[SCHAN_MAX_BUFFERS];
        struct sec_buffer_desc64 out;
        struct { uint64_t session; struct sec_buffer_desc64 *output; const void *buffer; uint32_t length;
                 int *output_buffer_idx; uint32_t *output_offset; } params =
            { p32->session, schan_desc_in(p32->output, &out, bufs), (const void *)(uintptr_t)p32->buffer, p32->length,
              (int *)(uintptr_t)p32->output_buffer_idx, (uint32_t *)(uintptr_t)p32->output_offset };
        return ntdll_schannel_unix_call(code, &params);
    }
    case 18: /* set_application_protocols */
    {
        const struct { uint64_t session; PTR32 buffer; unsigned int buflen; } *p32 = args;
        struct { uint64_t session; unsigned char *buffer; unsigned int buflen; } params =
            { p32->session, (unsigned char *)(uintptr_t)p32->buffer, p32->buflen };
        return ntdll_schannel_unix_call(code, &params);
    }
    default: /* process_attach/detach, dispose_session, get_enabled_protocols, get_key_signature_algorithm,
              * get_max_message_size, get_session_cipher_block_size, set_dtls_mtu, set_dtls_timeouts:
              * no pointers, same layout */
        return ntdll_schannel_unix_call(code, args);
    }
}

/* ---- bcrypt (dlls/bcrypt/gnutls.c, wow64_key_*) ----
 * Asymmetric keys share identical offsets for hdr, alg_id, private[] and u.a between 32-bit
 * and 64-bit, so they pass through directly. Symmetric keys have pointer fields in u.s and
 * are marshaled through a temporary 64-bit struct key on the stack. */

extern int ntdll_bcrypt_module_is_bcrypt(void *module);
extern NTSTATUS ntdll_bcrypt_unix_call(unsigned int code, void *args);

struct bcrypt_sym_key32 {
    uint32_t magic;
    uint32_t alg_id;
    uint64_t priv[3];
    uint32_t mode;
    uint32_t block_size;
    PTR32    vector;
    uint32_t vector_len;
    PTR32    secret;
    uint32_t secret_len;
};

struct bcrypt_sym_key64 {
    uint32_t       magic;
    uint32_t       alg_id;
    uint64_t       priv[3];
    uint32_t       mode;
    uint32_t       block_size;
    unsigned char *vector;
    uint32_t       vector_len;
    unsigned char *secret;
    unsigned       secret_len;
    unsigned char  cs_space[48];
};

static void bcrypt_sym_32to64(const struct bcrypt_sym_key32 *k32, struct bcrypt_sym_key64 *k64)
{
    k64->magic      = k32->magic;
    k64->alg_id     = k32->alg_id;
    k64->priv[0]    = k32->priv[0];
    k64->priv[1]    = k32->priv[1];
    k64->priv[2]    = k32->priv[2];
    k64->mode       = k32->mode;
    k64->block_size = k32->block_size;
    k64->vector     = (unsigned char *)(uintptr_t)k32->vector;
    k64->vector_len = k32->vector_len;
    k64->secret     = (unsigned char *)(uintptr_t)k32->secret;
    k64->secret_len = k32->secret_len;
}

static void bcrypt_sym_64to32(const struct bcrypt_sym_key64 *k64, struct bcrypt_sym_key32 *k32)
{
    k32->priv[0] = k64->priv[0];
    k32->priv[1] = k64->priv[1];
    k32->priv[2] = k64->priv[2];
}

static NTSTATUS bcrypt_call(unsigned int code, void *args)
{
    switch (code)
    {
    case 3: /* key_symmetric_set_auth_data */
    {
        const struct { PTR32 key, auth_data; uint32_t len; } *p32 = args;
        struct bcrypt_sym_key32 *k32 = (struct bcrypt_sym_key32 *)(uintptr_t)p32->key;
        struct bcrypt_sym_key64 k64;
        struct { void *key; unsigned char *auth_data; uint32_t len; } params;
        NTSTATUS st;
        if (!k32) return (NTSTATUS)0xC000000DL;
        bcrypt_sym_32to64(k32, &k64);
        params.key = &k64;
        params.auth_data = (unsigned char *)(uintptr_t)p32->auth_data;
        params.len = p32->len;
        st = ntdll_bcrypt_unix_call(code, &params);
        bcrypt_sym_64to32(&k64, k32);
        return st;
    }
    case 4: /* key_symmetric_encrypt */
    case 5: /* key_symmetric_decrypt */
    {
        const struct { PTR32 key, input; uint32_t input_len; PTR32 output; uint32_t output_len; } *p32 = args;
        struct bcrypt_sym_key32 *k32 = (struct bcrypt_sym_key32 *)(uintptr_t)p32->key;
        struct bcrypt_sym_key64 k64;
        struct { void *key; const unsigned char *input; unsigned input_len; unsigned char *output; uint32_t output_len; } params;
        NTSTATUS st;
        if (!k32) return (NTSTATUS)0xC000000DL;
        bcrypt_sym_32to64(k32, &k64);
        params.key = &k64;
        params.input = (const unsigned char *)(uintptr_t)p32->input;
        params.input_len = p32->input_len;
        params.output = (unsigned char *)(uintptr_t)p32->output;
        params.output_len = p32->output_len;
        st = ntdll_bcrypt_unix_call(code, &params);
        bcrypt_sym_64to32(&k64, k32);
        return st;
    }
    case 6: /* key_symmetric_get_tag */
    {
        const struct { PTR32 key, tag; uint32_t len; } *p32 = args;
        struct bcrypt_sym_key32 *k32 = (struct bcrypt_sym_key32 *)(uintptr_t)p32->key;
        struct bcrypt_sym_key64 k64;
        struct { void *key; unsigned char *tag; uint32_t len; } params;
        NTSTATUS st;
        if (!k32) return (NTSTATUS)0xC000000DL;
        bcrypt_sym_32to64(k32, &k64);
        params.key = &k64;
        params.tag = (unsigned char *)(uintptr_t)p32->tag;
        params.len = p32->len;
        st = ntdll_bcrypt_unix_call(code, &params);
        bcrypt_sym_64to32(&k64, k32);
        return st;
    }
    case 11: /* key_asymmetric_duplicate */
    {
        const struct { PTR32 key_orig, key_copy; } *p32 = args;
        struct { void *key_orig, *key_copy; } params = { (void *)(uintptr_t)p32->key_orig, (void *)(uintptr_t)p32->key_copy };
        return ntdll_bcrypt_unix_call(code, &params);
    }
    case 12: /* key_asymmetric_sign */
    {
        const struct { PTR32 key, padding, input; uint32_t input_len; PTR32 output; uint32_t output_len; PTR32 ret_len; uint32_t flags; } *p32 = args;
        struct { void *key, *padding; unsigned char *input; unsigned input_len; unsigned char *output;
                 uint32_t output_len; uint32_t *ret_len; unsigned flags; } params =
            { (void *)(uintptr_t)p32->key, (void *)(uintptr_t)p32->padding,
              (unsigned char *)(uintptr_t)p32->input, p32->input_len,
              (unsigned char *)(uintptr_t)p32->output, p32->output_len,
              (uint32_t *)(uintptr_t)p32->ret_len, p32->flags };
        return ntdll_bcrypt_unix_call(code, &params);
    }
    case 13: /* key_asymmetric_verify */
    {
        const struct { PTR32 key, padding, hash; uint32_t hash_len; PTR32 signature; uint32_t signature_len, flags; } *p32 = args;
        /* BCRYPT_PKCS1_PADDING_INFO { algorithm name } / BCRYPT_PSS_PADDING_INFO { name, salt length } */
        const uint32_t *pad32 = (const uint32_t *)(uintptr_t)p32->padding;
        struct { const uint16_t *alg; uint32_t salt; } pad = { 0, 0 };
        struct { void *key; void *padding; unsigned char *hash; unsigned hash_len; unsigned char *signature;
                 uint32_t signature_len; unsigned flags; } params =
            { (void *)(uintptr_t)p32->key, pad32 ? &pad : NULL, (unsigned char *)(uintptr_t)p32->hash, p32->hash_len,
              (unsigned char *)(uintptr_t)p32->signature, p32->signature_len, p32->flags };
        if (pad32)
        {
            pad.alg = (const uint16_t *)(uintptr_t)pad32[0];
            if (p32->flags & 0x8 /* BCRYPT_PAD_PSS */) pad.salt = pad32[1];
        }
        return ntdll_bcrypt_unix_call(code, &params);
    }
    case 15: /* key_asymmetric_export */
    {
        const struct { PTR32 key; uint32_t flags; PTR32 buf; uint32_t len; PTR32 ret_len; } *p32 = args;
        struct { void *key; uint32_t flags; unsigned char *buf; uint32_t len; uint32_t *ret_len; } params =
            { (void *)(uintptr_t)p32->key, p32->flags, (unsigned char *)(uintptr_t)p32->buf, p32->len,
              (uint32_t *)(uintptr_t)p32->ret_len };
        return ntdll_bcrypt_unix_call(code, &params);
    }
    case 16: /* key_asymmetric_import */
    {
        const struct { PTR32 key; uint32_t flags; PTR32 buf; uint32_t len; } *p32 = args;
        struct { void *key; uint32_t flags; unsigned char *buf; uint32_t len; } params =
            { (void *)(uintptr_t)p32->key, p32->flags, (unsigned char *)(uintptr_t)p32->buf, p32->len };
        return ntdll_bcrypt_unix_call(code, &params);
    }
    case 17: /* key_asymmetric_derive_key */
    {
        const struct { PTR32 privkey, pubkey, output; uint32_t output_len; PTR32 ret_len; } *p32 = args;
        struct { void *privkey, *pubkey; unsigned char *output; uint32_t output_len; uint32_t *ret_len; } params =
            { (void *)(uintptr_t)p32->privkey, (void *)(uintptr_t)p32->pubkey,
              (unsigned char *)(uintptr_t)p32->output, p32->output_len,
              (uint32_t *)(uintptr_t)p32->ret_len };
        return ntdll_bcrypt_unix_call(code, &params);
    }
    case 0: case 1:    /* process_attach / detach */
    case 2: case 7:    /* key_symmetric_vector_reset / destroy: the key itself, nothing read from it */
    case 8:            /* key_asymmetric_generate: the key itself */
    case 14:           /* key_asymmetric_destroy: the key itself */
        return ntdll_bcrypt_unix_call(code, args);
    }
    return STATUS_NOT_IMPLEMENTED;
}

/* ---- dwrite (dlls/dwrite/freetype.c, wow64_*) ---- */

extern int ntdll_dwrite_module_is_dwrite(void *module);
extern NTSTATUS ntdll_dwrite_unix_call(unsigned int code, void *args);

static NTSTATUS dwrite_call(unsigned int code, void *args)
{
    switch (code)
    {
    case 0: case 1:  /* process_attach / detach */
    case 3:          /* release_font_object: one 64-bit value */
        return ntdll_dwrite_unix_call(code, args);
    case 2:  /* create_font_object */
    {
        const struct { PTR32 data; uint64_t size; uint32_t index; PTR32 object; } *p32 = args;
        struct { const void *data; uint64_t size; unsigned int index; uint64_t *object; } params =
            { (const void *)(uintptr_t)p32->data, p32->size, p32->index, (uint64_t *)(uintptr_t)p32->object };
        return ntdll_dwrite_unix_call(code, &params);
    }
    case 4:  /* get_glyph_outline */
    {
        const struct { uint64_t object; uint32_t simulations, glyph; float emsize; PTR32 outline; } *p32 = args;
        struct outline32 { struct { PTR32 values; uint32_t count, size; } tags, points; } *o32 = (void *)(uintptr_t)p32->outline;
        /* struct dwrite_outline of ntdll_myos_dwrite.c: with 32-bit counts the points were looked for in the wrong place (every outline of
         * a 32-bit program was a page fault until 2026-12-24) */
        struct { struct { void *values; size_t count, size; } tags, points; } outline =
            { { (void *)(uintptr_t)o32->tags.values, o32->tags.count, o32->tags.size },
              { (void *)(uintptr_t)o32->points.values, o32->points.count, o32->points.size } };
        struct { uint64_t object; unsigned int simulations, glyph; float emsize; void *outline; } params =
            { p32->object, p32->simulations, p32->glyph, p32->emsize, &outline };
        NTSTATUS status = ntdll_dwrite_unix_call(code, &params);
        o32->points.count = (uint32_t)outline.points.count;
        o32->tags.count = (uint32_t)outline.tags.count;
        return status;
    }
    case 5:  /* get_glyph_count */
    {
        const struct { uint64_t object; PTR32 count; } *p32 = args;
        struct { uint64_t object; unsigned int *count; } params = { p32->object, (unsigned int *)(uintptr_t)p32->count };
        return ntdll_dwrite_unix_call(code, &params);
    }
    case 6:  /* get_glyph_advance */
    {
        const struct { uint64_t object; uint32_t glyph, mode; float emsize; PTR32 advance, has_contours; } *p32 = args;
        struct { uint64_t object; unsigned int glyph, mode; float emsize; int *advance; unsigned int *has_contours; } params =
            { p32->object, p32->glyph, p32->mode, p32->emsize, (int *)(uintptr_t)p32->advance,
              (unsigned int *)(uintptr_t)p32->has_contours };
        return ntdll_dwrite_unix_call(code, &params);
    }
    case 7:  /* get_glyph_bbox */
    {
        const struct { uint64_t object; uint32_t simulations, glyph; float emsize; float m[4]; PTR32 bbox; } *p32 = args;
        struct { uint64_t object; unsigned int simulations, glyph; float emsize; float m[4]; void *bbox; } params =
            { p32->object, p32->simulations, p32->glyph, p32->emsize,
              { p32->m[0], p32->m[1], p32->m[2], p32->m[3] }, (void *)(uintptr_t)p32->bbox };
        return ntdll_dwrite_unix_call(code, &params);
    }
    case 8:  /* get_glyph_bitmap */
    {
        const struct { uint64_t object; uint32_t simulations, glyph, mode; float emsize; float m[4]; int32_t bbox[4]; int pitch;
                       PTR32 bitmap, is_1bpp; } *p32 = args;
        struct { uint64_t object; unsigned int simulations, glyph, mode; float emsize; float m[4]; int32_t bbox[4]; int pitch;
                 unsigned char *bitmap; unsigned int *is_1bpp; } params =
            { p32->object, p32->simulations, p32->glyph, p32->mode, p32->emsize,
              { p32->m[0], p32->m[1], p32->m[2], p32->m[3] },
              { p32->bbox[0], p32->bbox[1], p32->bbox[2], p32->bbox[3] }, p32->pitch,
              (unsigned char *)(uintptr_t)p32->bitmap, (unsigned int *)(uintptr_t)p32->is_1bpp };
        return ntdll_dwrite_unix_call(code, &params);
    }
    case 9:  /* get_design_glyph_metrics */
    {
        const struct { uint64_t object; uint32_t simulations, glyph, upem, ascent; PTR32 metrics; } *p32 = args;
        struct { uint64_t object; unsigned int simulations, glyph, upem, ascent; void *metrics; } params =
            { p32->object, p32->simulations, p32->glyph, p32->upem, p32->ascent, (void *)(uintptr_t)p32->metrics };
        return ntdll_dwrite_unix_call(code, &params);
    }
    }
    return STATUS_NOT_IMPLEMENTED;
}

/* ---- winspool.drv (dlls/winspool.drv/cups.c): the machine's printers ---- */

extern int ntdll_winspool_module_is_winspool(void *module);

static NTSTATUS winspool_call(unsigned int code, void *args)
{
    static const uint16_t name[] = { 'M','y','O','S',' ','P','D','F',0 };
    static const uint16_t comment[] = { 'P','r','i','n','t','s',' ','i','n','t','o',' ','a',' ','P','D','F',' ','f','i','l','e',0 };
    switch (code)
    {
    case 0:  /* process_attach */
        return STATUS_SUCCESS;
    case 1:  /* enum_printers */
    {
        const struct { PTR32 printers, size, num; } *p32 = args;
        struct info32 { PTR32 name, comment, location; int is_default; } *info = (void *)(uintptr_t)p32->printers;
        uint32_t *size = (uint32_t *)(uintptr_t)p32->size, *num = (uint32_t *)(uintptr_t)p32->num;
        extern int ntdll_winspool_real_printers(const char **names, char *kinds, int max);
        const char *real[12]; char kind[12];
        int nreal = ntdll_winspool_real_printers(real, kind, 12);      /* USB printers, remembered network printers */
        uint32_t needed = (1 + (uint32_t)nreal) * sizeof(*info) + sizeof(name) + sizeof(comment);
        uint16_t *ptr;
        for (int i = 0; i < nreal; i++) { uint32_t l = 0; while (real[i][l]) l++; needed += (l + 1 + 8) * sizeof(uint16_t); }
        *num = 1 + (uint32_t)nreal;
        if (needed > *size || !info) { *size = needed; return (NTSTATUS)0x80000005; /* STATUS_BUFFER_OVERFLOW */ }
        ptr = (uint16_t *)(info + 1 + nreal);
        info->name = (PTR32)(uintptr_t)ptr;
        memcpy(ptr, name, sizeof(name));
        ptr += sizeof(name) / sizeof(uint16_t);
        info->comment = (PTR32)(uintptr_t)ptr;
        memcpy(ptr, comment, sizeof(comment));
        ptr += sizeof(comment) / sizeof(uint16_t);
        info->location = 0;
        info->is_default = 1;
        for (int i = 0; i < nreal; i++)
        {
            const char *c = kind[i] == 'u' ? "USB" : "Network";
            info[1 + i].name = (PTR32)(uintptr_t)ptr;
            for (int k = 0; real[i][k]; k++) *ptr++ = (unsigned char)real[i][k];
            *ptr++ = 0;
            info[1 + i].comment = (PTR32)(uintptr_t)ptr;
            for (int k = 0; c[k]; k++) *ptr++ = (unsigned char)c[k];
            *ptr++ = 0;
            info[1 + i].location = 0;
            info[1 + i].is_default = 0;
        }
        return STATUS_SUCCESS;
    }
    case 3:  /* get_ppd: none; winspool uses its built-in generic one */
    {
        const struct { PTR32 printer, ppd; } *p32 = args;
        return p32->printer ? (NTSTATUS)0xC00000BB /* STATUS_NOT_SUPPORTED */ : STATUS_SUCCESS;
    }
    }
    return STATUS_NOT_IMPLEMENTED;
}

/* ---- wineps.drv: our PDF printer driver (wine/myospdf); its device context is made
 *      in the 64-bit win32u (win32u_myos/myos_pdf_dc.c) ---- */

/* a function of the 64-bit win32u_myos.dll, which this program has long since */
static void *win32u_myos_function(const char *name)
{
    static const uint16_t dll[] = { 'w','i','n','3','2','u','_','m','y','o','s','.','d','l','l',0 };
    struct { uint16_t Length, MaximumLength; const uint16_t *Buffer; } us = { sizeof(dll) - 2, sizeof(dll), dll };
    extern NTSTATUS __stdcall LdrLoadDll(const uint16_t *path, uint32_t *flags, const void *name, void **module);
    void *module = NULL;
    if (LdrLoadDll(NULL, NULL, &us, &module) || !module) return NULL;
    return RtlFindExportedRoutineByName(module, name);
}

static NTSTATUS wineps_call(unsigned int code, void *args)
{
    typedef void *(*open_dc_fn)(const uint16_t *device, const void *devmode, const uint16_t *output);
    static open_dc_fn open_dc;
    const struct { PTR32 device, devmode, output, hdc; } *p32 = args;
    void *hdc;

    if (code == 1)      /* start a native MyOS program (the print tool for a finished document): path, arguments */
    {
        extern int __cdecl __myos_start_native(const unsigned short *path, const unsigned short *args);
        const struct { PTR32 path, args; } *s32 = args;
        return __myos_start_native((const unsigned short *)(uintptr_t)s32->path, (const unsigned short *)(uintptr_t)s32->args) > 0
               ? STATUS_SUCCESS : (NTSTATUS)0xC0000001;
    }
    if (code != 0) return STATUS_NOT_IMPLEMENTED;
    if (!open_dc) open_dc = (open_dc_fn)win32u_myos_function("__myos_pdf_open_dc");
    if (!open_dc) return STATUS_DLL_NOT_FOUND;
    hdc = open_dc((const uint16_t *)(uintptr_t)p32->device, (const void *)(uintptr_t)p32->devmode,
                  (const uint16_t *)(uintptr_t)p32->output);
    *(uint32_t *)(uintptr_t)p32->hdc = (uint32_t)(uintptr_t)hdc;
    return hdc ? STATUS_SUCCESS : (NTSTATUS)0xC0000001;
}

/* ---- libgallium_wgl.dll (Mesa iris, build/mesa_iris/myosdrm.c): the GPU syscall of a 32-bit process.
 *      code = GPU_OP_*, args = the 32-bit pointer or scalar argument; the uAPI structs
 *      (userland/gpu_uapi.h) have the same layout in both bitnesses ---- */

static NTSTATUS gpu_call(unsigned int code, void *args)
{
    if (code == 0x200)      /* SVGA_WINDOW (userland/svga_uapi.h): where a picture goes that lies in the display adapter of a virtual machine */
    {
        static int (__cdecl *place)(void *args);
        if (!place) place = (int (__cdecl *)(void *))win32u_myos_function("__myos_picture");
        return place ? place(args) : 0;
    }
    return (NTSTATUS)myos_gpu_ctl((int)code, (uint64_t)(uintptr_t)args);
}

/* ---- dnsapi.dll (dlls/dnsapi/libresolv.c, wow64_resolv_*): DNS servers, search list, queries
 *      (ntdll_myos_nsi.c takes the 64-bit layouts) ---- */

extern int ntdll_dnsapi_module_is_dnsapi(void *module);
extern NTSTATUS ntdll_dnsapi_unix_call(unsigned int code, void *args);

static NTSTATUS dnsapi_call(unsigned int code, void *args)
{
    switch (code)
    {
    case 0:     /* get_searchlist */
    {
        const struct { PTR32 list; PTR32 len; } *p32 = args;
        struct { void *list; void *len; } p = { (void *)(uintptr_t)p32->list, (void *)(uintptr_t)p32->len };
        return ntdll_dnsapi_unix_call(0, &p);
    }
    case 1:     /* get_serverlist */
    {
        const struct { uint16_t family; PTR32 addrs; PTR32 len; } *p32 = args;
        struct { uint16_t family; void *addrs; void *len; } p =
            { p32->family, (void *)(uintptr_t)p32->addrs, (void *)(uintptr_t)p32->len };
        return ntdll_dnsapi_unix_call(1, &p);
    }
    case 2:     /* set_serverlist: IP4_ARRAY, the same in both bitnesses */
        return ntdll_dnsapi_unix_call(2, args);
    case 3:     /* query */
    {
        const struct { PTR32 name; uint16_t type; uint32_t options; PTR32 buf; PTR32 len; } *p32 = args;
        struct { const char *name; uint16_t type; uint32_t options; void *buf; void *len; } p =
            { (const char *)(uintptr_t)p32->name, p32->type, p32->options,
              (void *)(uintptr_t)p32->buf, (void *)(uintptr_t)p32->len };
        return ntdll_dnsapi_unix_call(3, &p);
    }
    }
    return STATUS_NOT_IMPLEMENTED;
}

/* ---- handles ---- */

static const char marker_ws2_32, marker_crypt32, marker_secur32, marker_bcrypt, marker_dwrite, marker_winspool, marker_wineps, marker_localspl, marker_gpu, marker_dnsapi, marker_msv1_0, marker_qcap, marker_avicap;
extern int ntdll_qcap_module_is_qcap(void *module), ntdll_avicap_module_is_avicap(void *module);
extern NTSTATUS ntdll_qcap_wow64_call(unsigned int code, void *args), ntdll_avicap_wow64_call(unsigned int code, void *args);
extern int ntdll_msv1_0_module_is_msv1_0(void *module);
extern NTSTATUS ntdll_msv1_0_unix_call(unsigned int code, void *args);

/* the Unix library of a 32-bit module, 0 = it has none here */
NTSTATUS ntdll_wow64_unixlib_for_module(void *module, uint64_t *handle)
{
    if (!module) return STATUS_DLL_NOT_FOUND;
    if (ntdll_afd_module_is_ws2_32(module))
    {
        *handle = (uint64_t)(uintptr_t)&marker_ws2_32;
        return STATUS_SUCCESS;
    }
    if (ntdll_crypt32_module_is_crypt32(module))
    {
        *handle = (uint64_t)(uintptr_t)&marker_crypt32;
        return STATUS_SUCCESS;
    }
    if (ntdll_schannel_module_is_secur32(module))
    {
        *handle = (uint64_t)(uintptr_t)&marker_secur32;
        return STATUS_SUCCESS;
    }
    if (ntdll_bcrypt_module_is_bcrypt(module))
    {
        *handle = (uint64_t)(uintptr_t)&marker_bcrypt;
        return STATUS_SUCCESS;
    }
    if (ntdll_dwrite_module_is_dwrite(module))
    {
        *handle = (uint64_t)(uintptr_t)&marker_dwrite;
        return STATUS_SUCCESS;
    }
    if (ntdll_winspool_module_is_winspool(module))
    {
        *handle = (uint64_t)(uintptr_t)&marker_winspool;
        return STATUS_SUCCESS;
    }
    if (ntdll_dnsapi_module_is_dnsapi(module))
    {
        *handle = (uint64_t)(uintptr_t)&marker_dnsapi;
        return STATUS_SUCCESS;
    }
    if (ntdll_msv1_0_module_is_msv1_0(module))      /* its calls ignore their arguments: no 32-bit layout to convert */
    {
        *handle = (uint64_t)(uintptr_t)&marker_msv1_0;
        return STATUS_SUCCESS;
    }
    /* localspl.dll refuses to load without a Unix library; its calls (CUPS / lpr / pipe
     * ports) have nothing behind them here and fail */
    if (RtlFindExportedRoutineByName(module, "InitializePrintProvidor") && RtlFindExportedRoutineByName(module, "InitializePrintMonitor"))
    {
        *handle = (uint64_t)(uintptr_t)&marker_localspl;
        return STATUS_SUCCESS;
    }
    if (RtlFindExportedRoutineByName(module, "myos_gpu_unixlib"))
    {
        *handle = (uint64_t)(uintptr_t)&marker_gpu;
        return STATUS_SUCCESS;
    }
    if (ntdll_avicap_module_is_avicap(module))          /* the camera (ntdll_myos_qcap.c) */
    {
        *handle = (uint64_t)(uintptr_t)&marker_avicap;
        return STATUS_SUCCESS;
    }
    if (ntdll_qcap_module_is_qcap(module))
    {
        *handle = (uint64_t)(uintptr_t)&marker_qcap;
        return STATUS_SUCCESS;
    }
    if (RtlFindExportedRoutineByName(module, "myos_pdf_driver") && RtlFindExportedRoutineByName(module, "wine_driver_open_dc"))
    {
        *handle = (uint64_t)(uintptr_t)&marker_wineps;
        return STATUS_SUCCESS;
    }
    {   /* winegstreamer.dll, winedmo.dll: sound and film files; the table for 32-bit callers is the handle itself (ntdll_myos_media.c) */
        extern const void *ntdll_media_unix_handle(void *module, int wow64);
        extern void myos_generic_unixlib_register(const void *funcs);
        const void *funcs = ntdll_media_unix_handle(module, 1);
        if (funcs)
        {
            myos_generic_unixlib_register(funcs);
            *handle = (uint64_t)(uintptr_t)funcs;
            return STATUS_SUCCESS;
        }
    }
    return STATUS_DLL_NOT_FOUND;
}

/* 1 if `handle` is one of ours: *status holds the result of the call */
int ntdll_wow64_unix_call(void *handle, unsigned int code, void *args, NTSTATUS *status)
{
    if (handle == (void *)&marker_ws2_32)
    {
        *status = ws2_32_call(code, args);
        return 1;
    }
    if (handle == (void *)&marker_qcap)
    {
        *status = ntdll_qcap_wow64_call(code, args);
        return 1;
    }
    if (handle == (void *)&marker_avicap)
    {
        *status = ntdll_avicap_wow64_call(code, args);
        return 1;
    }
    if (handle == (void *)&marker_crypt32)
    {
        *status = crypt32_call(code, args);
        return 1;
    }
    if (handle == (void *)&marker_msv1_0)
    {
        *status = ntdll_msv1_0_unix_call(code, args);
        return 1;
    }
    if (handle == (void *)&marker_secur32)
    {
        *status = secur32_call(code, args);
        return 1;
    }
    if (handle == (void *)&marker_bcrypt)
    {
        *status = bcrypt_call(code, args);
        return 1;
    }
    if (handle == (void *)&marker_dwrite)
    {
        *status = dwrite_call(code, args);
        return 1;
    }
    if (handle == (void *)&marker_winspool)
    {
        *status = winspool_call(code, args);
        return 1;
    }
    if (handle == (void *)&marker_localspl)
    {
        *status = STATUS_NOT_IMPLEMENTED;
        return 1;
    }
    if (handle == (void *)&marker_wineps)
    {
        *status = wineps_call(code, args);
        return 1;
    }
    if (handle == (void *)&marker_gpu)
    {
        *status = gpu_call(code, args);
        return 1;
    }
    if (handle == (void *)&marker_dnsapi)
    {
        *status = dnsapi_call(code, args);
        return 1;
    }
    return 0;
}

#endif /* __x86_64__ */
