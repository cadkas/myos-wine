/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/*
 * ntdll_myos_schannel.c — Unix-side backend of Wine's secur32 schannel
 * provider, implemented on BearSSL.
 *
 * Wine's secur32.dll (PE) talks to its "unix library" through
 * __wine_unix_call(handle, code, args) with the enum schan_funcs codes from
 * dlls/secur32/secur32_priv.h.  Upstream implements that side with GnuTLS
 * (schannel_gnutls.c); MyOS has no GnuTLS, so this file provides the same
 * entry points on top of BearSSL (already used by the kernel and tls.dll).
 *
 * Model: secur32 never touches sockets.  It hands us TLS records in
 * SecBuffer descriptors (input) and expects the records we produce in other
 * SecBuffers (output).  That maps 1:1 onto BearSSL's engine API
 * (recvrec/sendrec = wire side, recvapp/sendapp = plaintext side).
 *
 * Certificate validation is NOT done here (same as upstream): the peer chain
 * is captured and exposed through unix_get_session_peer_certificate, and
 * wininet/winhttp verify it with crypt32 (root store served by
 * ntdll_myos_crypt32.c).
 *
 * Supported: TLS 1.0–1.2 client sessions, ECDHE/RSA key exchange, AES-GCM,
 * AES-CBC, ChaCha20-Poly1305, 3DES, SNI, ALPN.
 * Not supported: server sessions, client certificates, DTLS, TLS 1.3,
 * tls-unique channel bindings, renegotiation.
 */
#include "ntdll_myos_helpers.h"
#include "ntdll_myos_arch.h"
#include <stddef.h>
#include <stdint.h>
#include "bearssl.h"


extern int __attribute__((cdecl)) _vsnprintf(char *str, size_t len, const char *format, __builtin_va_list args);
/* Serial-visible logging (DbgPrint is filtered unless MYOS_WINE_DEBUG is on). */
static void schan_log(const char *fmt, ...)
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

/* ------------------------------------------------------------------------ */
/* Wine/Win32 definitions (kept local so this file needs no Wine headers)    */
/* ------------------------------------------------------------------------ */

typedef uint32_t SC_ULONG;
typedef uint32_t SC_DWORD;
typedef uint16_t SC_WCHAR;

#define SC_STATUS_SUCCESS            0
#define SC_STATUS_NOT_SUPPORTED      ((NTSTATUS)0xC00000BBL)
#define SC_STATUS_INVALID_PARAMETER  ((NTSTATUS)0xC000000DL)
#define SC_STATUS_NO_MEMORY          ((NTSTATUS)0xC0000017L)
#define SC_STATUS_INTERNAL_ERROR     ((NTSTATUS)0xC00000E5L)

#define SEC_E_OK                     0
#define SEC_E_INTERNAL_ERROR         ((NTSTATUS)0x80090304L)
#define SEC_I_CONTINUE_NEEDED        ((NTSTATUS)0x00090312L)
#define SEC_I_RENEGOTIATE            ((NTSTATUS)0x00090321L)
#define SEC_E_BUFFER_TOO_SMALL       ((NTSTATUS)0x80090321L)

#define SP_PROT_TLS1_0_CLIENT        0x00000080
#define SP_PROT_TLS1_1_CLIENT        0x00000200
#define SP_PROT_TLS1_2_CLIENT        0x00000800
#define SP_PROT_DTLS1_X              0x000C0000   /* DTLS1_0 | DTLS1_2, both directions */
#define SECPKG_CRED_INBOUND          0x00000001

/* Standard ALG_ID values (wincrypt.h) */
#define SC_CALG_SHA1                 0x8004
#define SC_CALG_SHA_256              0x800c
#define SC_CALG_SHA_384              0x800d
#define SC_CALG_RSA_SIGN             0x2400
#define SC_CALG_ECDSA                0x2203
#define SC_CALG_RSA_KEYX             0xa400
#define SC_CALG_ECDH_EPHEM           0xae06
#define SC_CALG_ECDH                 0xaa05
#define SC_CALG_AES_128              0x660e
#define SC_CALG_AES_256              0x6610
#define SC_CALG_3DES                 0x6603

#define SZ_ALG_MAX_SIZE 64

struct sec_buffer { SC_ULONG cbBuffer; SC_ULONG BufferType; void *pvBuffer; };
struct sec_buffer_desc { SC_ULONG ulVersion; SC_ULONG cBuffers; struct sec_buffer *pBuffers; };

typedef struct {
    SC_DWORD dwProtocol;
    unsigned int aiCipher;
    SC_DWORD dwCipherStrength;
    unsigned int aiHash;
    SC_DWORD dwHashStrength;
    unsigned int aiExch;
    SC_DWORD dwExchStrength;
} sc_connection_info;

typedef struct {
    SC_DWORD dwVersion;
    SC_DWORD dwProtocol;
    SC_DWORD dwCipherSuite;
    SC_DWORD dwBaseCipherSuite;
    SC_WCHAR szCipherSuite[SZ_ALG_MAX_SIZE];
    SC_WCHAR szCipher[SZ_ALG_MAX_SIZE];
    SC_DWORD dwCipherLen;
    SC_DWORD dwCipherBlockLen;
    SC_WCHAR szHash[SZ_ALG_MAX_SIZE];
    SC_DWORD dwHashLen;
    SC_WCHAR szExchange[SZ_ALG_MAX_SIZE];
    SC_DWORD dwMinExchangeLen;
    SC_DWORD dwMaxExchangeLen;
    SC_WCHAR szCertificate[SZ_ALG_MAX_SIZE];
    SC_DWORD dwKeyType;
} sc_cipher_info;

typedef struct {
    SC_DWORD ProtoNegoStatus;   /* 1 = success */
    SC_DWORD ProtoNegoExt;      /* 2 = ALPN */
    unsigned char ProtocolIdSize;
    unsigned char ProtocolId[255];
} sc_application_protocol;

typedef uint64_t schan_session;

typedef struct schan_credentials {
    SC_ULONG credential_use;
    SC_DWORD enabled_protocols;
    uint64_t credentials;
} schan_credentials;

struct session_params { schan_session session; };
struct allocate_certificate_credentials_params {
    schan_credentials *c; SC_ULONG cert_encoding; SC_ULONG cert_size;
    unsigned char *cert_blob; SC_ULONG key_size; unsigned char *key_blob;
};
struct create_session_params { schan_credentials *cred; schan_session *session; };
struct free_certificate_credentials_params { schan_credentials *c; };
struct get_application_protocol_params { schan_session session; sc_application_protocol *protocol; };
struct get_connection_info_params { schan_session session; sc_connection_info *info; };
struct get_cipher_info_params { schan_session session; sc_cipher_info *info; };
struct get_session_peer_certificate_params {
    schan_session session; unsigned char *buffer; SC_ULONG *bufsize; SC_ULONG *retcount;
};
struct get_unique_channel_binding_params { schan_session session; void *buffer; SC_ULONG *bufsize; };
enum control_token { CONTROL_TOKEN_NONE, CONTROL_TOKEN_SHUTDOWN, CONTROL_TOKEN_ALERT };
struct handshake_params {
    schan_session session;
    struct sec_buffer_desc *input;
    SC_ULONG input_size;
    struct sec_buffer_desc *output;
    SC_ULONG *input_offset;
    int *output_buffer_idx;
    SC_ULONG *output_offset;
    enum control_token control_token;
    unsigned int alert_type;
    unsigned int alert_number;
};
struct recv_params {
    schan_session session; struct sec_buffer_desc *input; SC_ULONG input_size;
    void *buffer; SC_ULONG *length;
};
struct send_params {
    schan_session session; struct sec_buffer_desc *output; const void *buffer;
    SC_ULONG length; int *output_buffer_idx; SC_ULONG *output_offset;
};
struct set_application_protocols_params { schan_session session; unsigned char *buffer; unsigned int buflen; };
struct set_dtls_mtu_params { schan_session session; unsigned int mtu; };
struct set_session_target_params { schan_session session; const char *target; };
struct set_dtls_timeouts_params { schan_session session; unsigned int retrans_timeout; unsigned int total_timeout; };

enum schan_funcs {
    unix_process_attach, unix_process_detach,
    unix_allocate_certificate_credentials, unix_create_session, unix_dispose_session,
    unix_free_certificate_credentials, unix_get_application_protocol, unix_get_cipher_info,
    unix_get_connection_info, unix_get_enabled_protocols, unix_get_key_signature_algorithm,
    unix_get_max_message_size, unix_get_session_cipher_block_size,
    unix_get_session_peer_certificate, unix_get_unique_channel_binding, unix_handshake,
    unix_recv, unix_send, unix_set_application_protocols, unix_set_dtls_mtu,
    unix_set_session_target, unix_set_dtls_timeouts, unix_funcs_count
};

/* ------------------------------------------------------------------------ */
/* Logging                                                                  */
/* ------------------------------------------------------------------------ */

#ifndef SCHAN_DEBUG
#define SCHAN_DEBUG 0
#endif
#define SCHAN_ERR(...)  schan_log("[SCHANNEL] " __VA_ARGS__)
#if SCHAN_DEBUG
#define SCHAN_TRACE(...) schan_log("[SCHANNEL] " __VA_ARGS__)
#else
#define SCHAN_TRACE(...) do { } while (0)
#endif

/* ------------------------------------------------------------------------ */
/* Peer certificate collector: an X.509 "engine" that records the DER chain  */
/* and extracts the end-entity public key, without validating anything.     */
/* ------------------------------------------------------------------------ */

#define SCHAN_MAX_CHAIN 8

struct chain_collector {
    const br_x509_class *vtable;
    br_x509_decoder_context dec;
    br_x509_pkey pkey;
    int have_pkey;
    int cert_index;               /* index of the certificate being received */
    unsigned char *certs[SCHAN_MAX_CHAIN];
    uint32_t cert_len[SCHAN_MAX_CHAIN];
    uint32_t cert_cap[SCHAN_MAX_CHAIN];
    int cert_count;
    int overflow;
};

static void collector_reset(struct chain_collector *c)
{
    for (int i = 0; i < SCHAN_MAX_CHAIN; i++) {
        if (c->certs[i]) myos_free(c->certs[i]);
        c->certs[i] = NULL;
        c->cert_len[i] = c->cert_cap[i] = 0;
    }
    c->cert_count = 0;
    c->cert_index = -1;
    c->have_pkey = 0;
    c->overflow = 0;
}

static void collector_start_chain(const br_x509_class **ctx, const char *server_name)
{
    struct chain_collector *c = (struct chain_collector *)ctx;
    (void)server_name;
    collector_reset(c);
}

static void collector_start_cert(const br_x509_class **ctx, uint32_t length)
{
    struct chain_collector *c = (struct chain_collector *)ctx;
    c->cert_index++;
    if (c->cert_index >= SCHAN_MAX_CHAIN) { c->overflow = 1; return; }
    c->certs[c->cert_index] = (unsigned char *)myos_alloc(length ? length : 1);
    c->cert_cap[c->cert_index] = c->certs[c->cert_index] ? length : 0;
    c->cert_len[c->cert_index] = 0;
    if (c->cert_index == 0)
        br_x509_decoder_init(&c->dec, NULL, NULL);
}

static void collector_append(const br_x509_class **ctx, const unsigned char *buf, size_t len)
{
    struct chain_collector *c = (struct chain_collector *)ctx;
    int i = c->cert_index;
    if (i < 0 || i >= SCHAN_MAX_CHAIN) return;
    if (c->certs[i] && c->cert_len[i] + len <= c->cert_cap[i]) {
        memcpy(c->certs[i] + c->cert_len[i], buf, len);
        c->cert_len[i] += (uint32_t)len;
    }
    if (i == 0)
        br_x509_decoder_push(&c->dec, buf, len);
}

static void collector_end_cert(const br_x509_class **ctx)
{
    struct chain_collector *c = (struct chain_collector *)ctx;
    int i = c->cert_index;
    if (i < 0 || i >= SCHAN_MAX_CHAIN) return;
    c->cert_count = i + 1;
    if (i == 0) {
        const br_x509_pkey *pk;
        if (br_x509_decoder_last_error(&c->dec) == 0 && (pk = br_x509_decoder_get_pkey(&c->dec))) {
            c->pkey = *pk;
            c->have_pkey = 1;
        }
    }
}

static unsigned collector_end_chain(const br_x509_class **ctx)
{
    struct chain_collector *c = (struct chain_collector *)ctx;
    if (c->cert_count == 0) return BR_ERR_X509_EMPTY_CHAIN;
    if (!c->have_pkey) return BR_ERR_X509_WRONG_KEY_TYPE;
    return 0;   /* trust decision is made by crypt32 later */
}

static const br_x509_pkey *collector_get_pkey(const br_x509_class *const *ctx, unsigned *usages)
{
    struct chain_collector *c = (struct chain_collector *)ctx;
    if (!c->have_pkey) return NULL;
    if (usages) *usages = BR_KEYTYPE_KEYX | BR_KEYTYPE_SIGN;
    return &c->pkey;
}

static const br_x509_class collector_vtable = {
    sizeof(struct chain_collector),
    collector_start_chain,
    collector_start_cert,
    collector_append,
    collector_end_cert,
    collector_end_chain,
    collector_get_pkey
};

/* ------------------------------------------------------------------------ */
/* Session                                                                   */
/* ------------------------------------------------------------------------ */

#define SCHAN_MAX_ALPN 16

struct schan_bear_session {
    br_ssl_client_context sc;
    br_x509_minimal_context xc_minimal;   /* required by br_ssl_client_init_full, then replaced */
    struct chain_collector xc;
    unsigned char iobuf[BR_SSL_BUFSIZE_BIDI];
    char target[256];
    int reset_done;
    int handshake_done;
    uint32_t rec_remaining;               /* bytes still to feed of the current input record */
    const char *alpn_names[SCHAN_MAX_ALPN];
    char alpn_storage[512];
    size_t alpn_count;
};

/* Dummy trust anchor for br_ssl_client_init_full (the X.509 engine is
 * replaced by the collector right after init, as tls.dll does). */
static const br_x509_trust_anchor dummy_ta = { { 0 }, 0, { 0, { { 0, 0, 0, 0 } } } };

static inline struct schan_bear_session *session_from_handle(schan_session h)
{
    return (struct schan_bear_session *)(uintptr_t)h;
}

/* ------------------------------------------------------------------------ */
/* SecBuffer walker (mirrors schannel_gnutls.c get_buffer semantics)         */
/* ------------------------------------------------------------------------ */

struct bufwalk {
    struct sec_buffer_desc *desc;
    int idx;            /* -1 before the first buffer */
    SC_ULONG offset;    /* offset inside the current buffer */
    size_t limit;       /* remaining byte budget, ~0 = unlimited */
};

static void bw_init(struct bufwalk *w, struct sec_buffer_desc *desc, size_t limit)
{
    w->desc = desc; w->idx = -1; w->offset = 0; w->limit = limit;
}

static int bw_next_idx(struct bufwalk *w)
{
    if (w->idx == -1) return w->desc->cBuffers ? 0 : -1;
    if ((SC_ULONG)w->idx == w->desc->cBuffers - 1) return -1;
    return w->idx + 1;
}

/* Returns a pointer to up to *count bytes at the current position, or NULL.
 * Does not advance; caller calls bw_advance(w, n) after use. */
static unsigned char *bw_get(struct bufwalk *w, size_t *count)
{
    struct sec_buffer *b;
    size_t max_count;

    if (!w->desc) return NULL;
    if (w->idx == -1) {
        int n = bw_next_idx(w);
        if (n == -1) return NULL;
        w->idx = n;
    }
    b = &w->desc->pBuffers[w->idx];
    max_count = b->cbBuffer - w->offset;
    if (w->limit != (size_t)~0 && w->limit < max_count) max_count = w->limit;
    while (!max_count) {
        int n = bw_next_idx(w);
        if (n == -1) return NULL;
        w->idx = n;
        w->offset = 0;
        b = &w->desc->pBuffers[n];
        max_count = b->cbBuffer;
        if (w->limit != (size_t)~0 && w->limit < max_count) max_count = w->limit;
    }
    if (*count > max_count) *count = max_count;
    return (unsigned char *)b->pvBuffer + w->offset;
}

static void bw_advance(struct bufwalk *w, size_t n)
{
    w->offset += (SC_ULONG)n;
    if (w->limit != (size_t)~0) w->limit -= n;
}

/* ------------------------------------------------------------------------ */
/* Engine plumbing                                                           */
/* ------------------------------------------------------------------------ */

/* Move every pending outgoing record into the output buffers.
 * Returns 0 if output space ran out while records were still pending. */
static int drain_output(struct schan_bear_session *s, struct bufwalk *out)
{
    br_ssl_engine_context *eng = &s->sc.eng;
    for (;;) {
        unsigned st = br_ssl_engine_current_state(eng);
        size_t blen, n;
        unsigned char *rec, *dst;
        if (!(st & BR_SSL_SENDREC)) return 1;
        rec = br_ssl_engine_sendrec_buf(eng, &blen);
        if (!rec || !blen) return 1;
        n = blen;
        dst = bw_get(out, &n);
        if (!dst || !n) return 0;
        memcpy(dst, rec, n);
        br_ssl_engine_sendrec_ack(eng, n);
        bw_advance(out, n);
    }
}

/* Feed at most one TLS record (or the rest of a partially fed one) from the
 * input buffers into the engine.  Respecting record boundaries matters: the
 * PE side computes SECBUFFER_EXTRA from the consumed byte count, so we must
 * never swallow records the engine did not need to finish the handshake.
 * Returns the number of bytes fed (0 = nothing available). */
static size_t feed_input(struct schan_bear_session *s, struct bufwalk *in)
{
    br_ssl_engine_context *eng = &s->sc.eng;
    size_t fed = 0;

    for (;;) {
        size_t avail = (size_t)~0, take, blen;
        unsigned char *src, *dst;

        if (!(br_ssl_engine_current_state(eng) & BR_SSL_RECVREC)) break;
        src = bw_get(in, &avail);
        if (!src || !avail) break;

        if (s->rec_remaining == 0) {
            if (avail < 5) { s->rec_remaining = (uint32_t)avail; }   /* degenerate: feed what we have */
            else s->rec_remaining = 5u + (((uint32_t)src[3] << 8) | src[4]);
        }
        take = avail < s->rec_remaining ? avail : s->rec_remaining;

        dst = br_ssl_engine_recvrec_buf(eng, &blen);
        if (!dst || !blen) break;
        if (take > blen) take = blen;
        memcpy(dst, src, take);
        br_ssl_engine_recvrec_ack(eng, take);
        bw_advance(in, take);
        s->rec_remaining -= (uint32_t)take;
        fed += take;
        if (s->rec_remaining == 0) break;   /* one record per call */
    }
    return fed;
}

static void log_engine_error(struct schan_bear_session *s, const char *where)
{
    int err = br_ssl_engine_last_error(&s->sc.eng);
    SCHAN_ERR("%s: BearSSL error %d (target '%s')\n", where, err, s->target);
}

static void apply_versions(struct schan_bear_session *s, SC_DWORD enabled)
{
    unsigned min = 0, max = 0;
    if (enabled & SP_PROT_TLS1_0_CLIENT) { min = BR_TLS10; max = BR_TLS10; }
    if (enabled & SP_PROT_TLS1_1_CLIENT) { if (!min) min = BR_TLS11; max = BR_TLS11; }
    if (enabled & SP_PROT_TLS1_2_CLIENT) { if (!min) min = BR_TLS12; max = BR_TLS12; }
    if (!min) { min = BR_TLS10; max = BR_TLS12; }   /* nothing specific requested (or only TLS 1.3): allow all we have */
    br_ssl_engine_set_versions(&s->sc.eng, min, max);
}

/* ------------------------------------------------------------------------ */
/* Cipher suite descriptions                                                 */
/* ------------------------------------------------------------------------ */

struct suite_desc {
    uint16_t suite;
    const char *name;         /* IANA name */
    const char *cipher;       /* "AES" / "3DES" / "CHACHA20_POLY1305" */
    unsigned cipher_alg;      /* ALG_ID */
    unsigned cipher_bits;
    unsigned block_len;
    const char *mode;         /* "GCM" / "CBC" / "" */
    const char *hash;         /* "SHA256" ... */
    unsigned hash_alg;
    unsigned hash_bits;       /* 0 for AEAD */
    const char *exchange;     /* "ECDHE" / "RSA" / "ECDH" */
    unsigned exch_alg;
    const char *cert;         /* "RSA" / "ECDSA" */
    unsigned sig_alg;
};

#define S_ECDHE_ECDSA "ECDHE", SC_CALG_ECDH_EPHEM, "ECDSA", SC_CALG_ECDSA
#define S_ECDHE_RSA   "ECDHE", SC_CALG_ECDH_EPHEM, "RSA",   SC_CALG_RSA_SIGN
#define S_ECDH_ECDSA  "ECDH",  SC_CALG_ECDH,       "ECDSA", SC_CALG_ECDSA
#define S_ECDH_RSA    "ECDH",  SC_CALG_ECDH,       "RSA",   SC_CALG_RSA_SIGN
#define S_RSA         "RSA",   SC_CALG_RSA_KEYX,   "RSA",   SC_CALG_RSA_SIGN
#define C_AES128_GCM  "AES", SC_CALG_AES_128, 128, 16, "GCM", "SHA256", SC_CALG_SHA_256, 0
#define C_AES256_GCM  "AES", SC_CALG_AES_256, 256, 16, "GCM", "SHA384", SC_CALG_SHA_384, 0
#define C_CHACHA      "CHACHA20_POLY1305", 0, 256, 1, "", "SHA256", SC_CALG_SHA_256, 0
#define C_AES128_SHA256 "AES", SC_CALG_AES_128, 128, 16, "CBC", "SHA256", SC_CALG_SHA_256, 256
#define C_AES256_SHA384 "AES", SC_CALG_AES_256, 256, 16, "CBC", "SHA384", SC_CALG_SHA_384, 384
#define C_AES256_SHA256 "AES", SC_CALG_AES_256, 256, 16, "CBC", "SHA256", SC_CALG_SHA_256, 256
#define C_AES128_SHA  "AES", SC_CALG_AES_128, 128, 16, "CBC", "SHA1", SC_CALG_SHA1, 160
#define C_AES256_SHA  "AES", SC_CALG_AES_256, 256, 16, "CBC", "SHA1", SC_CALG_SHA1, 160
#define C_3DES        "3DES", SC_CALG_3DES, 168, 8, "CBC", "SHA1", SC_CALG_SHA1, 160

static const struct suite_desc suites[] = {
    { 0xC02B, "ECDHE_ECDSA_WITH_AES_128_GCM_SHA256",       C_AES128_GCM,   S_ECDHE_ECDSA },
    { 0xC02C, "ECDHE_ECDSA_WITH_AES_256_GCM_SHA384",       C_AES256_GCM,   S_ECDHE_ECDSA },
    { 0xCCA9, "ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256", C_CHACHA,       S_ECDHE_ECDSA },
    { 0xC023, "ECDHE_ECDSA_WITH_AES_128_CBC_SHA256",       C_AES128_SHA256, S_ECDHE_ECDSA },
    { 0xC024, "ECDHE_ECDSA_WITH_AES_256_CBC_SHA384",       C_AES256_SHA384, S_ECDHE_ECDSA },
    { 0xC009, "ECDHE_ECDSA_WITH_AES_128_CBC_SHA",          C_AES128_SHA,   S_ECDHE_ECDSA },
    { 0xC00A, "ECDHE_ECDSA_WITH_AES_256_CBC_SHA",          C_AES256_SHA,   S_ECDHE_ECDSA },
    { 0xC008, "ECDHE_ECDSA_WITH_3DES_EDE_CBC_SHA",         C_3DES,         S_ECDHE_ECDSA },
    { 0xC02F, "ECDHE_RSA_WITH_AES_128_GCM_SHA256",         C_AES128_GCM,   S_ECDHE_RSA },
    { 0xC030, "ECDHE_RSA_WITH_AES_256_GCM_SHA384",         C_AES256_GCM,   S_ECDHE_RSA },
    { 0xCCA8, "ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256",   C_CHACHA,       S_ECDHE_RSA },
    { 0xC027, "ECDHE_RSA_WITH_AES_128_CBC_SHA256",         C_AES128_SHA256, S_ECDHE_RSA },
    { 0xC028, "ECDHE_RSA_WITH_AES_256_CBC_SHA384",         C_AES256_SHA384, S_ECDHE_RSA },
    { 0xC013, "ECDHE_RSA_WITH_AES_128_CBC_SHA",            C_AES128_SHA,   S_ECDHE_RSA },
    { 0xC014, "ECDHE_RSA_WITH_AES_256_CBC_SHA",            C_AES256_SHA,   S_ECDHE_RSA },
    { 0xC012, "ECDHE_RSA_WITH_3DES_EDE_CBC_SHA",           C_3DES,         S_ECDHE_RSA },
    { 0xC02D, "ECDH_ECDSA_WITH_AES_128_GCM_SHA256",        C_AES128_GCM,   S_ECDH_ECDSA },
    { 0xC02E, "ECDH_ECDSA_WITH_AES_256_GCM_SHA384",        C_AES256_GCM,   S_ECDH_ECDSA },
    { 0xC025, "ECDH_ECDSA_WITH_AES_128_CBC_SHA256",        C_AES128_SHA256, S_ECDH_ECDSA },
    { 0xC026, "ECDH_ECDSA_WITH_AES_256_CBC_SHA384",        C_AES256_SHA384, S_ECDH_ECDSA },
    { 0xC004, "ECDH_ECDSA_WITH_AES_128_CBC_SHA",           C_AES128_SHA,   S_ECDH_ECDSA },
    { 0xC005, "ECDH_ECDSA_WITH_AES_256_CBC_SHA",           C_AES256_SHA,   S_ECDH_ECDSA },
    { 0xC003, "ECDH_ECDSA_WITH_3DES_EDE_CBC_SHA",          C_3DES,         S_ECDH_ECDSA },
    { 0xC031, "ECDH_RSA_WITH_AES_128_GCM_SHA256",          C_AES128_GCM,   S_ECDH_RSA },
    { 0xC032, "ECDH_RSA_WITH_AES_256_GCM_SHA384",          C_AES256_GCM,   S_ECDH_RSA },
    { 0xC029, "ECDH_RSA_WITH_AES_128_CBC_SHA256",          C_AES128_SHA256, S_ECDH_RSA },
    { 0xC02A, "ECDH_RSA_WITH_AES_256_CBC_SHA384",          C_AES256_SHA384, S_ECDH_RSA },
    { 0xC00E, "ECDH_RSA_WITH_AES_128_CBC_SHA",             C_AES128_SHA,   S_ECDH_RSA },
    { 0xC00F, "ECDH_RSA_WITH_AES_256_CBC_SHA",             C_AES256_SHA,   S_ECDH_RSA },
    { 0xC00D, "ECDH_RSA_WITH_3DES_EDE_CBC_SHA",            C_3DES,         S_ECDH_RSA },
    { 0x009C, "RSA_WITH_AES_128_GCM_SHA256",               C_AES128_GCM,   S_RSA },
    { 0x009D, "RSA_WITH_AES_256_GCM_SHA384",               C_AES256_GCM,   S_RSA },
    { 0x003C, "RSA_WITH_AES_128_CBC_SHA256",               C_AES128_SHA256, S_RSA },
    { 0x003D, "RSA_WITH_AES_256_CBC_SHA256",               C_AES256_SHA256, S_RSA },
    { 0x002F, "RSA_WITH_AES_128_CBC_SHA",                  C_AES128_SHA,   S_RSA },
    { 0x0035, "RSA_WITH_AES_256_CBC_SHA",                  C_AES256_SHA,   S_RSA },
    { 0x000A, "RSA_WITH_3DES_EDE_CBC_SHA",                 C_3DES,         S_RSA },
};

static const struct suite_desc *session_suite(struct schan_bear_session *s)
{
    br_ssl_session_parameters sp;
    br_ssl_engine_get_session_parameters(&s->sc.eng, &sp);
    for (size_t i = 0; i < sizeof(suites) / sizeof(suites[0]); i++)
        if (suites[i].suite == sp.cipher_suite) return &suites[i];
    return &suites[8];   /* ECDHE_RSA_WITH_AES_128_GCM_SHA256 as a generic stand-in */
}

static SC_DWORD session_protocol(struct schan_bear_session *s)
{
    switch (br_ssl_engine_get_version(&s->sc.eng)) {
    case BR_TLS10: return SP_PROT_TLS1_0_CLIENT;
    case BR_TLS11: return SP_PROT_TLS1_1_CLIENT;
    case BR_TLS12: return SP_PROT_TLS1_2_CLIENT;
    default:       return 0;
    }
}

static void wstr_set(SC_WCHAR *dst, const char *src)
{
    size_t i = 0;
    while (src[i] && i < SZ_ALG_MAX_SIZE - 1) { dst[i] = (SC_WCHAR)(unsigned char)src[i]; i++; }
    dst[i] = 0;
}

static void wstr_cat(SC_WCHAR *dst, const char *src)
{
    size_t i = 0, j = 0;
    while (dst[i]) i++;
    while (src[j] && i < SZ_ALG_MAX_SIZE - 1) dst[i++] = (SC_WCHAR)(unsigned char)src[j++];
    dst[i] = 0;
}

/* ------------------------------------------------------------------------ */
/* Unix-call implementations                                                 */
/* ------------------------------------------------------------------------ */

static NTSTATUS schan_process_attach(void *args)
{
    (void)args;
    return SC_STATUS_SUCCESS;
}

static NTSTATUS schan_process_detach(void *args)
{
    (void)args;
    return SC_STATUS_SUCCESS;
}

static NTSTATUS schan_get_enabled_protocols(void *args)
{
    (void)args;
    return (NTSTATUS)(SP_PROT_TLS1_0_CLIENT | SP_PROT_TLS1_1_CLIENT | SP_PROT_TLS1_2_CLIENT);
}

static NTSTATUS schan_allocate_certificate_credentials(void *args)
{
    struct allocate_certificate_credentials_params *p = args;
    if (p->cert_blob && p->cert_size)
        SCHAN_ERR("client certificates are not supported, continuing without\n");
    p->c->credentials = 1;   /* non-zero opaque handle: nothing to keep */
    return SC_STATUS_SUCCESS;
}

static NTSTATUS schan_free_certificate_credentials(void *args)
{
    struct free_certificate_credentials_params *p = args;
    p->c->credentials = 0;
    return SC_STATUS_SUCCESS;
}

static NTSTATUS schan_create_session(void *args)
{
    struct create_session_params *p = args;
    schan_credentials *cred = p->cred;
    struct schan_bear_session *s;
    unsigned char seed[32];

    *p->session = 0;
    if (cred->credential_use == SECPKG_CRED_INBOUND) {
        SCHAN_ERR("server-side TLS sessions are not supported\n");
        return SC_STATUS_NOT_SUPPORTED;
    }
    if (cred->enabled_protocols & SP_PROT_DTLS1_X) {
        SCHAN_ERR("DTLS is not supported\n");
        return SC_STATUS_NOT_SUPPORTED;
    }

    s = (struct schan_bear_session *)ntdll_myos_zalloc(sizeof(*s));
    if (!s) return SC_STATUS_NO_MEMORY;

    br_ssl_client_init_full(&s->sc, &s->xc_minimal, &dummy_ta, 1);
    s->xc.vtable = &collector_vtable;
    collector_reset(&s->xc);
    br_ssl_engine_set_x509(&s->sc.eng, &s->xc.vtable);
    br_ssl_engine_set_buffer(&s->sc.eng, s->iobuf, sizeof(s->iobuf), 1);

    memset(seed, 0, sizeof(seed));
    myos_random_bytes(seed, sizeof(seed));
    {
        /* Mix in timing so two sessions never share a seed even if the
         * kernel RNG returned nothing. */
        uint32_t t = myos_uptime();
        uint64_t tsc = myos_arch_cycles();
        seed[0] ^= (unsigned char)t; seed[1] ^= (unsigned char)(t >> 8);
        for (int i = 0; i < 8; i++) seed[8 + i] ^= (unsigned char)(tsc >> (8 * i));
    }
    br_ssl_engine_inject_entropy(&s->sc.eng, seed, sizeof(seed));

    apply_versions(s, cred->enabled_protocols);

    *p->session = (schan_session)(uintptr_t)s;
    SCHAN_TRACE("create_session -> %p (protocols 0x%x)\n", s, (unsigned)cred->enabled_protocols);
    return SC_STATUS_SUCCESS;
}

static NTSTATUS schan_dispose_session(void *args)
{
    struct session_params *p = args;
    struct schan_bear_session *s = session_from_handle(p->session);
    if (!s) return SC_STATUS_SUCCESS;
    collector_reset(&s->xc);
    myos_free(s);
    return SC_STATUS_SUCCESS;
}

static NTSTATUS schan_set_session_target(void *args)
{
    struct set_session_target_params *p = args;
    struct schan_bear_session *s = session_from_handle(p->session);
    size_t i = 0;
    if (!s) return SC_STATUS_INVALID_PARAMETER;
    if (p->target)
        while (p->target[i] && i < sizeof(s->target) - 1) { s->target[i] = p->target[i]; i++; }
    s->target[i] = 0;
    return SC_STATUS_SUCCESS;
}

static void ensure_reset(struct schan_bear_session *s)
{
    if (s->reset_done) return;
    if (s->alpn_count)
        br_ssl_engine_set_protocol_names(&s->sc.eng, s->alpn_names, s->alpn_count);
    br_ssl_client_reset(&s->sc, s->target[0] ? s->target : NULL, 0);
    s->reset_done = 1;
    s->rec_remaining = 0;
}

static NTSTATUS schan_handshake(void *args)
{
    struct handshake_params *p = args;
    struct schan_bear_session *s = session_from_handle(p->session);
    br_ssl_engine_context *eng;
    struct bufwalk in, out;
    NTSTATUS status = SEC_I_CONTINUE_NEEDED;

    if (!s) return SC_STATUS_INVALID_PARAMETER;
    eng = &s->sc.eng;

    bw_init(&in, p->input, p->input_size);
    bw_init(&out, p->output, (size_t)~0);

    if (p->control_token == CONTROL_TOKEN_SHUTDOWN) {
        if (s->reset_done && !(br_ssl_engine_current_state(eng) & BR_SSL_CLOSED))
            br_ssl_engine_close(eng);
        drain_output(s, &out);
        status = SEC_E_OK;
        goto done;
    }
    if (p->control_token == CONTROL_TOKEN_ALERT) {
        /* BearSSL has no API to emit arbitrary alerts; a close is the nearest
         * useful behaviour for fatal alerts, warnings are simply dropped. */
        if (p->alert_type == 2 /* TLS1_ALERT_FATAL */ && s->reset_done)
            br_ssl_engine_close(eng);
        drain_output(s, &out);
        status = SEC_E_OK;
        goto done;
    }

    ensure_reset(s);

    for (;;) {
        unsigned st = br_ssl_engine_current_state(eng);
        if (st & BR_SSL_CLOSED) {
            log_engine_error(s, "handshake");
            status = SEC_E_INTERNAL_ERROR;
            break;
        }
        if (st & BR_SSL_SENDREC) {
            if (!drain_output(s, &out)) {
                SCHAN_ERR("handshake: output token buffer too small\n");
                status = SEC_E_INTERNAL_ERROR;
                break;
            }
            continue;
        }
        if (st & BR_SSL_SENDAPP) {
            if (!s->handshake_done) {
                const struct suite_desc *d = session_suite(s);
                schan_log("handshake done: '%s' TLS 0x%x suite 0x%x %s\n", s->target,
                          br_ssl_engine_get_version(eng), d->suite, d->name);
            }
            s->handshake_done = 1;
            status = SEC_E_OK;
            break;
        }
        if (st & BR_SSL_RECVREC) {
            if (!feed_input(s, &in)) { status = SEC_I_CONTINUE_NEEDED; break; }
            continue;
        }
        status = SEC_E_INTERNAL_ERROR;
        break;
    }

done:
    *p->input_offset = in.offset;
    *p->output_buffer_idx = out.idx;
    *p->output_offset = out.offset;
    SCHAN_TRACE("handshake -> 0x%x (in %u/%u, out %u)\n", (unsigned)status,
                (unsigned)in.offset, (unsigned)p->input_size, (unsigned)out.offset);
    return status;
}

static size_t copy_app_data(struct schan_bear_session *s, unsigned char *dst, size_t max)
{
    br_ssl_engine_context *eng = &s->sc.eng;
    size_t total = 0;
    while (total < max) {
        size_t blen, n;
        unsigned char *src;
        if (!(br_ssl_engine_current_state(eng) & BR_SSL_RECVAPP)) break;
        src = br_ssl_engine_recvapp_buf(eng, &blen);
        if (!src || !blen) break;
        n = blen < max - total ? blen : max - total;
        memcpy(dst + total, src, n);
        br_ssl_engine_recvapp_ack(eng, n);
        total += n;
    }
    return total;
}

/* Debug switch MYOS_TLS_DUMP=<part of a host name> (environment or C:\MYOS\DEBUG.ENV): the
 * application data of sessions to matching hosts is appended in clear to
 * C:\T\tls\<pid>.<session>.out (sent) and .in (received).  For finding out what a
 * closed-source program really sends; the files hold credentials - they stay on the
 * machine, and nothing is written without the switch. */
extern const char *myos_dbgenv(const char *key);
static void tls_dump(struct schan_bear_session *s, int in, const unsigned char *data, size_t len)
{
    static int checked;
    static char want[64];
    char path[96];
    const char *t;
    int fd, i, hit = 0;

    if (!checked) {
        const char *v = myos_dbgenv("MYOS_TLS_DUMP");
        for (i = 0; v && v[i] && i < (int)sizeof(want) - 1; i++) want[i] = v[i];
        want[v ? i : 0] = 0;
        checked = 1;
    }
    if (!want[0] || !len || !s) return;
    for (t = s->target; *t && !hit; t++) {
        for (i = 0; want[i] && t[i] == want[i]; i++) ;
        if (!want[i]) hit = 1;
    }
    if (!hit) return;
    _snprintf(path, sizeof(path), "C:\\T\\tls\\%d.%x.%s", myos_get_pid(), (unsigned)((uintptr_t)s >> 4) & 0xffffff, in ? "in" : "out");
    fd = myos_fopen(path, 2 /* FMODE_APPEND */);
    if (fd < 0) fd = myos_fopen(path, 1 /* FMODE_WRITE */);
    if (fd < 0) return;
    myos_fwrite(fd, data, (int)len);
    myos_fclose(fd);
}

/* What a server answers, without anything of its contents: "[HTTP] 'host' answers 403" for a refusal (400 and more, the first 40 of a process); with MYOS_HTTP_STATUS=1 (environment or
 * C:\\MYOS\\DEBUG.ENV) every answer, and what was asked: method and path, never what follows a '?', and long parts of a path (names, numbers of accounts) left out.
 * Microsoft's Paint only said "could not be generated at the moment" (2026-12-31). */
extern const char *myos_dbgenv(const char *key);
static int http_all(void)
{
    static int on = -1;
    if (on < 0) { const char *v = myos_dbgenv("MYOS_HTTP_STATUS"); on = v && v[0] == '1'; }
    return on;
}
static void note_answer(struct schan_bear_session *s, const char *b, size_t n)
{
    static int lines;
    int code;
    if (n < 12 || memcmp(b, "HTTP/1.", 7) || b[8] != ' ' || b[9] < '1' || b[9] > '5' || b[10] < '0' || b[10] > '9' || b[11] < '0' || b[11] > '9') return;
    code = (b[9] - '0') * 100 + (b[10] - '0') * 10 + b[11] - '0';
    if (!http_all() && (code < 400 || __sync_add_and_fetch(&lines, 1) > 40)) return;
    schan_log("[HTTP] '%s' answers %d\n", s->target, code);
}
static void note_question(struct schan_bear_session *s, const char *b, size_t n)
{
    char line[120];
    size_t i, k = 0, part = 0;
    if (!http_all() || n < 16 || (memcmp(b, "GET ", 4) && memcmp(b, "POST ", 5) && memcmp(b, "PUT ", 4) && memcmp(b, "DELETE ", 7) && memcmp(b, "PATCH ", 6))) return;
    for (i = 0; i < n && k < sizeof(line) - 6 && b[i] != '?' && b[i] != '\r' && b[i] != '\n'; i++) {
        size_t e = i;
        if (b[i] == ' ' && k > 7 && i > 7) break;                              /* the version */
        if (!i || b[i - 1] == '/' || b[i - 1] == ' ') {                        /* a part of the path: how long is it? */
            while (e < n && b[e] != '/' && b[e] != '?' && b[e] != ' ' && b[e] != '\r') e++;
            part = e - i;
            if (part > 24) { memcpy(line + k, "...", 3); k += 3; i = e - 1; continue; }
        }
        line[k++] = b[i] >= 32 && b[i] < 127 ? b[i] : '.';
    }
    line[k] = 0;
    schan_log("[HTTP] '%s' is asked: %s\n", s->target, line);
}

static NTSTATUS schan_recv(void *args)
{
    struct recv_params *p = args;
    struct schan_bear_session *s = session_from_handle(p->session);
    br_ssl_engine_context *eng;
    struct bufwalk in;
    size_t want, got;

    if (!s) return SC_STATUS_INVALID_PARAMETER;
    eng = &s->sc.eng;
    want = *p->length;

    bw_init(&in, p->input, p->input_size);
    s->rec_remaining = 0;   /* the PE side always hands us whole records */

    /* Plaintext already decrypted by an earlier call (e.g. a record that was
     * part of the handshake input) is delivered first. */
    got = copy_app_data(s, (unsigned char *)p->buffer, want);

    /* Feed the record(s) handed to us; the PE side passes exactly one. */
    while (got < want) {
        unsigned st = br_ssl_engine_current_state(eng);
        if (st & BR_SSL_CLOSED) break;
        if (st & BR_SSL_RECVAPP) {
            got += copy_app_data(s, (unsigned char *)p->buffer + got, want - got);
            continue;
        }
        if (st & BR_SSL_RECVREC) {
            if (!feed_input(s, &in)) break;
            continue;
        }
        break;
    }

    if (!got && (br_ssl_engine_current_state(eng) & BR_SSL_CLOSED)) {
        int err = br_ssl_engine_last_error(eng);
        if (err != 0) {
            log_engine_error(s, "recv");
            return SEC_E_INTERNAL_ERROR;
        }
        /* clean close_notify: zero bytes, SEC_E_OK (same as GnuTLS returning 0) */
        schan_log("recv: peer closed the session ('%s')\n", s->target);
    }

    tls_dump(s, 1, (const unsigned char *)p->buffer, got);
    note_answer(s, (const char *)p->buffer, got);
    *p->length = (SC_ULONG)got;
    return SEC_E_OK;
}

static NTSTATUS schan_send(void *args)
{
    struct send_params *p = args;
    struct schan_bear_session *s = session_from_handle(p->session);
    br_ssl_engine_context *eng;
    struct bufwalk out;
    size_t total = 0;

    if (!s) return SC_STATUS_INVALID_PARAMETER;
    eng = &s->sc.eng;
    bw_init(&out, p->output, (size_t)~0);
    note_question(s, (const char *)p->buffer, p->length);

    while (total < p->length) {
        unsigned st = br_ssl_engine_current_state(eng);
        size_t blen, n;
        unsigned char *dst;
        if (st & BR_SSL_CLOSED) {
            log_engine_error(s, "send");
            return SEC_E_INTERNAL_ERROR;
        }
        if (st & BR_SSL_SENDREC) {
            if (!drain_output(s, &out)) return SEC_I_CONTINUE_NEEDED;
            continue;
        }
        if (!(st & BR_SSL_SENDAPP)) return SEC_E_INTERNAL_ERROR;
        dst = br_ssl_engine_sendapp_buf(eng, &blen);
        if (!dst || !blen) return SEC_E_INTERNAL_ERROR;
        n = blen < p->length - total ? blen : p->length - total;
        tls_dump(s, 0, (const unsigned char *)p->buffer + total, n);
        memcpy(dst, (const unsigned char *)p->buffer + total, n);
        br_ssl_engine_sendapp_ack(eng, n);
        total += n;
        br_ssl_engine_flush(eng, 0);
        if (!drain_output(s, &out)) return SEC_I_CONTINUE_NEEDED;
    }
    br_ssl_engine_flush(eng, 0);
    if (!drain_output(s, &out)) return SEC_I_CONTINUE_NEEDED;

    *p->output_buffer_idx = out.idx;
    *p->output_offset = out.offset;
    return SEC_E_OK;
}

static NTSTATUS schan_get_session_cipher_block_size(void *args)
{
    struct session_params *p = args;
    struct schan_bear_session *s = session_from_handle(p->session);
    if (!s) return 0;
    return (NTSTATUS)session_suite(s)->block_len;
}

static NTSTATUS schan_get_max_message_size(void *args)
{
    (void)args;
    return 16384;   /* TLS plaintext record limit; BearSSL's default buffers hold that */
}

static NTSTATUS schan_get_connection_info(void *args)
{
    struct get_connection_info_params *p = args;
    struct schan_bear_session *s = session_from_handle(p->session);
    const struct suite_desc *d;
    if (!s) return SC_STATUS_INVALID_PARAMETER;
    d = session_suite(s);
    p->info->dwProtocol = session_protocol(s);
    p->info->aiCipher = d->cipher_alg;
    p->info->dwCipherStrength = d->cipher_bits;
    p->info->aiHash = d->hash_alg;
    p->info->dwHashStrength = d->hash_bits;
    p->info->aiExch = d->exch_alg;
    p->info->dwExchStrength = 0;
    return SEC_E_OK;
}

static NTSTATUS schan_get_cipher_info(void *args)
{
    struct get_cipher_info_params *p = args;
    struct schan_bear_session *s = session_from_handle(p->session);
    sc_cipher_info *info = p->info;
    const struct suite_desc *d;
    br_ssl_session_parameters sp;
    char bits[8]; int n = 0; unsigned v;

    if (!s) return SC_STATUS_INVALID_PARAMETER;
    d = session_suite(s);
    br_ssl_engine_get_session_parameters(&s->sc.eng, &sp);

    memset(info, 0, sizeof(*info));
    info->dwVersion = 1;
    switch (br_ssl_engine_get_version(&s->sc.eng)) {
    case BR_TLS10: info->dwProtocol = 0x0301; break;
    case BR_TLS11: info->dwProtocol = 0x0302; break;
    default:       info->dwProtocol = 0x0303; break;
    }
    info->dwCipherSuite = sp.cipher_suite;
    info->dwBaseCipherSuite = sp.cipher_suite;
    wstr_set(info->szCipher, d->cipher);
    info->dwCipherLen = d->cipher_bits;
    info->dwCipherBlockLen = d->block_len * 8;
    wstr_set(info->szHash, d->hash_bits ? d->hash : "");
    info->dwHashLen = d->hash_bits;
    wstr_set(info->szExchange, d->exchange);
    info->dwMinExchangeLen = 0;
    info->dwMaxExchangeLen = 65536;
    wstr_set(info->szCertificate, d->cert);
    info->dwKeyType = 0;

    /* TLS_<exchange>_<cert>_WITH_<cipher>_<bits>_<mode>_<hash> */
    wstr_set(info->szCipherSuite, "TLS_");
    wstr_cat(info->szCipherSuite, d->exchange);
    wstr_cat(info->szCipherSuite, "_");
    wstr_cat(info->szCipherSuite, d->cert);
    wstr_cat(info->szCipherSuite, "_WITH_");
    wstr_cat(info->szCipherSuite, d->cipher);
    wstr_cat(info->szCipherSuite, "_");
    v = d->cipher_bits;
    if (v == 0) bits[n++] = '0';
    else { char tmp[8]; int t = 0; while (v) { tmp[t++] = (char)('0' + v % 10); v /= 10; } while (t) bits[n++] = tmp[--t]; }
    bits[n] = 0;
    wstr_cat(info->szCipherSuite, bits);
    if (d->mode[0]) { wstr_cat(info->szCipherSuite, "_"); wstr_cat(info->szCipherSuite, d->mode); }
    wstr_cat(info->szCipherSuite, "_");
    wstr_cat(info->szCipherSuite, d->hash);
    return SEC_E_OK;
}

static NTSTATUS schan_get_unique_channel_binding(void *args)
{
    struct get_unique_channel_binding_params *p = args;
    (void)p;
    return SEC_E_INTERNAL_ERROR;   /* tls-unique is not exposed by BearSSL */
}

static NTSTATUS schan_get_key_signature_algorithm(void *args)
{
    struct session_params *p = args;
    struct schan_bear_session *s = session_from_handle(p->session);
    if (!s) return 0;
    return (NTSTATUS)session_suite(s)->sig_alg;
}

static NTSTATUS schan_get_session_peer_certificate(void *args)
{
    struct get_session_peer_certificate_params *p = args;
    struct schan_bear_session *s = session_from_handle(p->session);
    struct chain_collector *c;
    unsigned int size, count;
    SC_ULONG *sizes;
    unsigned char *ptr;

    if (!s) return SEC_E_INTERNAL_ERROR;
    c = &s->xc;
    count = (unsigned int)c->cert_count;
    if (!count) return SEC_E_INTERNAL_ERROR;

    size = count * (unsigned int)sizeof(SC_ULONG);
    for (unsigned int i = 0; i < count; i++) size += c->cert_len[i];

    if (!p->buffer || *p->bufsize < size) {
        *p->bufsize = size;
        return SEC_E_BUFFER_TOO_SMALL;
    }
    sizes = (SC_ULONG *)p->buffer;
    ptr = p->buffer + count * sizeof(SC_ULONG);
    for (unsigned int i = 0; i < count; i++) {
        sizes[i] = c->cert_len[i];
        memcpy(ptr, c->certs[i], c->cert_len[i]);
        ptr += c->cert_len[i];
    }
    *p->bufsize = size;
    *p->retcount = count;
    return SEC_E_OK;
}

static NTSTATUS schan_set_application_protocols(void *args)
{
    struct set_application_protocols_params *p = args;
    struct schan_bear_session *s = session_from_handle(p->session);
    unsigned int extension_len, extension, offset = 0;
    unsigned short list_len;
    size_t store = 0;

    if (!s) return SC_STATUS_INVALID_PARAMETER;
    if (sizeof(extension_len) > p->buflen) return SC_STATUS_INVALID_PARAMETER;
    memcpy(&extension_len, p->buffer + offset, sizeof(extension_len)); offset += 4;
    if (offset + sizeof(extension) > p->buflen) return SC_STATUS_INVALID_PARAMETER;
    memcpy(&extension, p->buffer + offset, sizeof(extension)); offset += 4;
    if (extension != 2 /* SecApplicationProtocolNegotiationExt_ALPN */) return SC_STATUS_NOT_SUPPORTED;
    if (offset + sizeof(list_len) > p->buflen) return SC_STATUS_INVALID_PARAMETER;
    memcpy(&list_len, p->buffer + offset, sizeof(list_len)); offset += 2;
    if (offset + list_len > p->buflen) return SC_STATUS_INVALID_PARAMETER;

    s->alpn_count = 0;
    {
        unsigned char *b = p->buffer + offset;
        unsigned int remaining = list_len, pos = 0;
        while (remaining) {
            unsigned int len = b[pos++];
            remaining--;
            if (!len || len > remaining) return SC_STATUS_INVALID_PARAMETER;
            if (s->alpn_count < SCHAN_MAX_ALPN && store + len + 1 <= sizeof(s->alpn_storage)) {
                memcpy(s->alpn_storage + store, b + pos, len);
                s->alpn_storage[store + len] = 0;
                s->alpn_names[s->alpn_count++] = s->alpn_storage + store;
                store += len + 1;
            }
            remaining -= len;
            pos += len;
        }
    }
    if (s->alpn_count && s->reset_done)
        br_ssl_engine_set_protocol_names(&s->sc.eng, s->alpn_names, s->alpn_count);
    return SC_STATUS_SUCCESS;
}

static NTSTATUS schan_get_application_protocol(void *args)
{
    struct get_application_protocol_params *p = args;
    struct schan_bear_session *s = session_from_handle(p->session);
    const char *sel;
    size_t len = 0;

    memset(p->protocol, 0, sizeof(*p->protocol));
    if (!s) return SEC_E_OK;
    sel = br_ssl_engine_get_selected_protocol(&s->sc.eng);
    if (!sel) return SEC_E_OK;
    while (sel[len]) len++;
    if (len && len <= sizeof(p->protocol->ProtocolId)) {
        p->protocol->ProtoNegoStatus = 1;   /* SecApplicationProtocolNegotiationStatus_Success */
        p->protocol->ProtoNegoExt = 2;      /* SecApplicationProtocolNegotiationExt_ALPN */
        p->protocol->ProtocolIdSize = (unsigned char)len;
        memcpy(p->protocol->ProtocolId, sel, len);
    }
    return SEC_E_OK;
}

static NTSTATUS schan_set_dtls_mtu(void *args)
{
    (void)args;
    return SC_STATUS_NOT_SUPPORTED;
}

static NTSTATUS schan_set_dtls_timeouts(void *args)
{
    (void)args;
    return SC_STATUS_NOT_SUPPORTED;
}

/* ------------------------------------------------------------------------ */
/* Dispatch                                                                  */
/* ------------------------------------------------------------------------ */

typedef NTSTATUS (*schan_unix_fn)(void *args);

static const schan_unix_fn schan_unix_funcs[unix_funcs_count] = {
    schan_process_attach,
    schan_process_detach,
    schan_allocate_certificate_credentials,
    schan_create_session,
    schan_dispose_session,
    schan_free_certificate_credentials,
    schan_get_application_protocol,
    schan_get_cipher_info,
    schan_get_connection_info,
    schan_get_enabled_protocols,
    schan_get_key_signature_algorithm,
    schan_get_max_message_size,
    schan_get_session_cipher_block_size,
    schan_get_session_peer_certificate,
    schan_get_unique_channel_binding,
    schan_handshake,
    schan_recv,
    schan_send,
    schan_set_application_protocols,
    schan_set_dtls_mtu,
    schan_set_session_target,
    schan_set_dtls_timeouts,
};

void *ntdll_schannel_unix_handle(void)
{
    return (void *)schan_unix_funcs;
}

int ntdll_schannel_module_is_secur32(void *module)
{
    return module && RtlFindExportedRoutineByName(module, "InitSecurityInterfaceW") &&
           RtlFindExportedRoutineByName(module, "SealMessage");
}

NTSTATUS ntdll_schannel_unix_call(unsigned int code, void *args)
{
    if (code >= unix_funcs_count) return (NTSTATUS)0xC0000002L; /* STATUS_NOT_IMPLEMENTED */
    return schan_unix_funcs[code](args);
}
