/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/*
 * ntdll_myos_bcrypt.c — Unix-side backend of Wine's bcrypt.dll on BearSSL.
 *
 * Wine's bcrypt.dll keeps hashing, RNG and key-blob parsing on the PE side
 * and delegates the actual public-key mathematics (and symmetric ciphers) to
 * a unix library (upstream: gnutls.c).  crypt32 needs exactly the asymmetric
 * part to verify X.509 certificate signatures on ECC keys:
 *
 *   BCryptImportKeyPair(BCRYPT_ECCPUBLIC_BLOB / BCRYPT_RSAPUBLIC_BLOB)
 *     -> unix_key_asymmetric_import
 *   BCryptVerifySignature(hash, signature)
 *     -> unix_key_asymmetric_verify
 *   BCryptDestroyKey / BCryptDuplicateKey / BCryptExportKey
 *     -> unix_key_asymmetric_destroy / _duplicate / _export
 *
 * Implemented: RSA (PKCS#1 v1.5 and PSS) and ECDSA (P-256/P-384/P-521)
 * signature verification, public-key import/export/duplicate.
 * Symmetric ciphers: AES (CBC, ECB, CFB8, GCM) and 3DES (CBC, ECB), see below.
 * Not implemented (STATUS_NOT_IMPLEMENTED): key
 * generation, signing, encryption/decryption, DH/ECDH secret agreement, DSA.
 *
 * The struct layouts below mirror dlls/bcrypt/bcrypt_internal.h; the backend
 * only touches key->hdr/alg_id/private[] and key->u.a, exactly like upstream.
 */
#include "ntdll_myos_helpers.h"
#include "ntdll_myos_arch.h"
#include <stddef.h>
#include <stdint.h>
#include "bearssl.h"

extern void * __attribute__((stdcall)) RtlFindExportedRoutineByName(void *ImageBase, const char *Name);
extern int __attribute__((cdecl)) _vsnprintf(char *str, size_t len, const char *format, __builtin_va_list args);

#define BC_STATUS_SUCCESS            0
#define BC_STATUS_NOT_IMPLEMENTED    ((NTSTATUS)0xC0000002L)
#define BC_STATUS_INVALID_PARAMETER  ((NTSTATUS)0xC000000DL)
#define BC_STATUS_NO_MEMORY          ((NTSTATUS)0xC0000017L)
#define BC_STATUS_BUFFER_TOO_SMALL   ((NTSTATUS)0xC0000023L)
#define BC_STATUS_NOT_SUPPORTED      ((NTSTATUS)0xC00000BBL)
#define BC_STATUS_INTERNAL_ERROR     ((NTSTATUS)0xC00000E5L)
#define BC_STATUS_INVALID_SIGNATURE  ((NTSTATUS)0xC000A000L)

/* ---- bcrypt_internal.h mirror ------------------------------------------ */

enum alg_id {
    ALG_ID_3DES, ALG_ID_AES, ALG_ID_RC4,
    ALG_ID_SHA256, ALG_ID_SHA384, ALG_ID_SHA512, ALG_ID_SHA1, ALG_ID_MD5, ALG_ID_MD4, ALG_ID_MD2,
    ALG_ID_RSA,
    ALG_ID_DH, ALG_ID_ECDH, ALG_ID_ECDH_P256, ALG_ID_ECDH_P384, ALG_ID_ECDH_P521,
    ALG_ID_RSA_SIGN, ALG_ID_ECDSA, ALG_ID_ECDSA_P256, ALG_ID_ECDSA_P384, ALG_ID_ECDSA_P521, ALG_ID_DSA,
    ALG_ID_RNG, ALG_ID_PBKDF2,
};
enum ecc_curve_id { ECC_CURVE_NONE, ECC_CURVE_25519, ECC_CURVE_P256R1, ECC_CURVE_P384R1, ECC_CURVE_P521R1 };

struct bc_object { uint32_t magic; };
struct bc_key_asymmetric {
    uint32_t bitlen;
    enum ecc_curve_id curve_id;
    unsigned flags;
    unsigned char dss_seed[24];   /* DSSSEED: DWORD counter + BYTE seed[20] */
};
enum bc_chain_mode { BC_MODE_CBC, BC_MODE_ECB, BC_MODE_CFB, BC_MODE_CCM, BC_MODE_GCM };
struct bc_key_symmetric {         /* the head of struct key_symmetric; a CRITICAL_SECTION follows */
    enum bc_chain_mode mode;
    uint32_t block_size;
    unsigned char *vector;
    uint32_t vector_len;
    unsigned char *secret;
    unsigned secret_len;
    unsigned char cs_space[48];
};
struct key_symmetric_set_auth_data_params { struct bc_key *key; unsigned char *auth_data; uint32_t len; };
struct key_symmetric_crypt_params {
    struct bc_key *key; const unsigned char *input; unsigned input_len;
    unsigned char *output; uint32_t output_len;
};
struct key_symmetric_get_tag_params { struct bc_key *key; unsigned char *tag; uint32_t len; };

struct bc_key {
    struct bc_object hdr;
    enum alg_id alg_id;
    uint64_t private[3];
    union {
        struct bc_key_symmetric s;
        struct bc_key_asymmetric a;
    } u;
};

struct key_asymmetric_duplicate_params { struct bc_key *key_orig; struct bc_key *key_copy; };
struct key_asymmetric_sign_params {
    struct bc_key *key; void *padding; unsigned char *input; unsigned input_len;
    unsigned char *output; uint32_t output_len; uint32_t *ret_len; unsigned flags;
};
struct key_asymmetric_verify_params {
    struct bc_key *key; void *padding; unsigned char *hash; unsigned hash_len;
    unsigned char *signature; uint32_t signature_len; unsigned flags;
};
struct key_asymmetric_export_params { struct bc_key *key; uint32_t flags; unsigned char *buf; uint32_t len; uint32_t *ret_len; };
struct key_asymmetric_import_params { struct bc_key *key; uint32_t flags; unsigned char *buf; uint32_t len; };
struct key_asymmetric_derive_key_params {
    struct bc_key *privkey; struct bc_key *pubkey;
    unsigned char *output; uint32_t output_len; uint32_t *ret_len;
};

#define KEY_IMPORT_FLAG_PUBLIC 0x1
#define KEY_EXPORT_FLAG_PUBLIC 0x1
#define BCRYPT_PAD_PKCS1 0x2
#define BCRYPT_PAD_PSS   0x8

enum key_funcs {
    unix_process_attach, unix_process_detach,
    unix_key_symmetric_vector_reset, unix_key_symmetric_set_auth_data, unix_key_symmetric_encrypt,
    unix_key_symmetric_decrypt, unix_key_symmetric_get_tag, unix_key_symmetric_destroy,
    unix_key_asymmetric_generate, unix_key_asymmetric_decrypt, unix_key_asymmetric_encrypt,
    unix_key_asymmetric_duplicate, unix_key_asymmetric_sign, unix_key_asymmetric_verify,
    unix_key_asymmetric_destroy, unix_key_asymmetric_export, unix_key_asymmetric_import,
    unix_key_asymmetric_derive_key, unix_funcs_count,
};

/* ---- backend key data --------------------------------------------------- */

#define BK_RSA 1
#define BK_EC  2

struct bkey {
    int kind;
    /* RSA */
    unsigned char *n; size_t nlen;
    unsigned char *e; size_t elen;
    /* EC:
     * NIST (P-256/P-384/P-521): q = 0x04 || X || Y (big-endian), d = scalar (big-endian).
     * Curve25519: q = 32-byte RFC 7748 u-coord (little-endian), d = 32-byte scalar (big-endian for BearSSL). */
    int curve;
    unsigned char *q; size_t qlen;
    unsigned char *d; size_t dlen;
};

static struct bkey *bkey_of(struct bc_key *key)
{
    return (struct bkey *)(uintptr_t)key->private[0];
}

static void bkey_free(struct bkey *k)
{
    if (!k) return;
    if (k->n) myos_free(k->n);
    if (k->e) myos_free(k->e);
    if (k->q) myos_free(k->q);
    if (k->d) { memset(k->d, 0, k->dlen); myos_free(k->d); }
    myos_free(k);
}

static void bc_reverse_copy(unsigned char *dst, const unsigned char *src, size_t len)
{
    for (size_t i = 0; i < len; i++) dst[i] = src[len - 1 - i];
}

static uint32_t curve_coord_len(int curve)
{
    switch (curve) {
    case BR_EC_curve25519: return 32;
    case BR_EC_secp256r1:  return 32;
    case BR_EC_secp384r1:  return 48;
    case BR_EC_secp521r1:  return 66;
    default:               return 0;
    }
}

static void bc_init_drbg(br_hmac_drbg_context *drbg)
{
    unsigned char seed[48];
    uint32_t t = myos_uptime();
    uint64_t tsc = myos_arch_cycles();
    memset(seed, 0, sizeof(seed));
    myos_random_bytes(seed, sizeof(seed));
    seed[0] ^= (unsigned char)t;
    seed[1] ^= (unsigned char)(t >> 8);
    seed[2] ^= (unsigned char)(t >> 16);
    seed[3] ^= (unsigned char)(t >> 24);
    for (int i = 0; i < 8; i++) seed[8 + i] ^= (unsigned char)(tsc >> (8 * i));
    br_hmac_drbg_init(drbg, &br_sha256_vtable, seed, sizeof(seed));
    memset(seed, 0, sizeof(seed));
}

static void bc_log(const char *fmt, ...)
{
    char buf[256];
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    _vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
    __builtin_va_end(ap);
    buf[sizeof(buf) - 1] = 0;
    myos_print(buf);
}

/* ---- import --------------------------------------------------------------- */

static NTSTATUS import_rsa(struct bc_key *key, unsigned char *buf, uint32_t len)
{
    /* BCRYPT_RSAKEY_BLOB: Magic, BitLength, cbPublicExp, cbModulus, cbPrime1, cbPrime2; then e, n, (p, q) */
    uint32_t magic, cb_e, cb_n;
    struct bkey *k;
    if (len < 24) return BC_STATUS_INVALID_PARAMETER;
    memcpy(&magic, buf, 4);
    memcpy(&cb_e, buf + 8, 4);
    memcpy(&cb_n, buf + 12, 4);
    if (magic != 0x31415352 && magic != 0x32415352 && magic != 0x33415352) return BC_STATUS_INVALID_PARAMETER;
    if (24u + cb_e + cb_n > len || !cb_e || !cb_n) return BC_STATUS_INVALID_PARAMETER;

    k = (struct bkey *)ntdll_myos_zalloc(sizeof(*k));
    if (!k) return BC_STATUS_NO_MEMORY;
    k->kind = BK_RSA;
    k->e = (unsigned char *)ntdll_myos_memdup(buf + 24, cb_e); k->elen = cb_e;
    k->n = (unsigned char *)ntdll_myos_memdup(buf + 24 + cb_e, cb_n); k->nlen = cb_n;
    if (!k->e || !k->n) { bkey_free(k); return BC_STATUS_NO_MEMORY; }

    bkey_free(bkey_of(key));
    key->private[0] = (uint64_t)(uintptr_t)k;
    if (magic != 0x31415352)
        bc_log("[BCRYPT] RSA private key imported: only the public part is usable (no signing)\n");
    return BC_STATUS_SUCCESS;
}

static int curve_from_key(struct bc_key *key, uint32_t magic)
{
    switch (key->alg_id) {
    case ALG_ID_ECDSA_P256: case ALG_ID_ECDH_P256: return BR_EC_secp256r1;
    case ALG_ID_ECDSA_P384: case ALG_ID_ECDH_P384: return BR_EC_secp384r1;
    case ALG_ID_ECDSA_P521: case ALG_ID_ECDH_P521: return BR_EC_secp521r1;
    case ALG_ID_ECDH: case ALG_ID_ECDSA:
        switch (key->u.a.curve_id) {
        case ECC_CURVE_25519:  return (key->alg_id == ALG_ID_ECDH) ? BR_EC_curve25519 : 0;
        case ECC_CURVE_P256R1: return BR_EC_secp256r1;
        case ECC_CURVE_P384R1: return BR_EC_secp384r1;
        case ECC_CURVE_P521R1: return BR_EC_secp521r1;
        default: break;
        }
        /* fall back to the blob magic */
        switch (magic) {
        case 0x31534345: case 0x32534345: case 0x314b4345: case 0x324b4345: return BR_EC_secp256r1;
        case 0x33534345: case 0x34534345: case 0x334b4345: case 0x344b4345: return BR_EC_secp384r1;
        case 0x35534345: case 0x36534345: case 0x354b4345: case 0x364b4345: return BR_EC_secp521r1;
        default: return 0;
        }
    default: return 0;
    }
}

static NTSTATUS import_ecc(struct bc_key *key, uint32_t flags, unsigned char *buf, uint32_t len)
{
    /* BCRYPT_ECCKEY_BLOB: dwMagic, cbKey; then X, Y (, d) each cbKey bytes */
    uint32_t magic, cb, expected_cb;
    int is_pub = (flags & KEY_IMPORT_FLAG_PUBLIC) != 0;
    struct bkey *k;
    int curve;
    if (len < 8) return BC_STATUS_INVALID_PARAMETER;
    memcpy(&magic, buf, 4);
    memcpy(&cb, buf + 4, 4);
    if (!cb || 8u + (is_pub ? 2u : 3u) * cb > len) return BC_STATUS_INVALID_PARAMETER;
    curve = curve_from_key(key, magic);
    if (!curve) {
        bc_log("[BCRYPT] unsupported ECC curve (alg %u, magic 0x%x)\n", (unsigned)key->alg_id, (unsigned)magic);
        return BC_STATUS_NOT_IMPLEMENTED;
    }
    expected_cb = curve_coord_len(curve);
    if (cb != expected_cb) return BC_STATUS_INVALID_PARAMETER;

    k = (struct bkey *)ntdll_myos_zalloc(sizeof(*k));
    if (!k) return BC_STATUS_NO_MEMORY;
    k->kind = BK_EC;
    k->curve = curve;

    if (!is_pub) {
        k->dlen = cb;
        k->d = (unsigned char *)ntdll_myos_zalloc(cb);
        if (!k->d) { bkey_free(k); return BC_STATUS_NO_MEMORY; }
        if (curve == BR_EC_curve25519)
            bc_reverse_copy(k->d, buf + 8 + 2 * cb, cb);   /* RFC 7748 LE -> BearSSL BE scalar */
        else
            memcpy(k->d, buf + 8 + 2 * cb, cb);
    }

    if (curve == BR_EC_curve25519) {
        int all_zero = 1;
        k->qlen = 32;
        k->q = (unsigned char *)ntdll_myos_zalloc(32);
        if (!k->q) { bkey_free(k); return BC_STATUS_NO_MEMORY; }
        memcpy(k->q, buf + 8, 32);
        for (uint32_t i = 0; i < 32; i++) if (k->q[i]) { all_zero = 0; break; }
        if (all_zero && k->d) {
            br_ec_private_key sk = { curve, k->d, k->dlen };
            br_ec_public_key pk;
            br_ec_compute_pub(br_ec_get_default(), &pk, k->q, &sk);
        }
    } else {
        int all_zero = 1;
        k->qlen = 1 + 2 * cb;
        k->q = (unsigned char *)ntdll_myos_zalloc(k->qlen);
        if (!k->q) { bkey_free(k); return BC_STATUS_NO_MEMORY; }
        k->q[0] = 0x04;
        memcpy(k->q + 1, buf + 8, 2 * cb);
        for (uint32_t i = 0; i < 2 * cb; i++) if (k->q[1 + i]) { all_zero = 0; break; }
        if (all_zero && k->d) {
            br_ec_private_key sk = { curve, k->d, k->dlen };
            br_ec_public_key pk;
            br_ec_compute_pub(br_ec_get_default(), &pk, k->q, &sk);
        }
    }

    bkey_free(bkey_of(key));
    key->private[0] = (uint64_t)(uintptr_t)k;
    return BC_STATUS_SUCCESS;
}

static NTSTATUS bc_key_asymmetric_import(void *args)
{
    struct key_asymmetric_import_params *p = args;
    struct bc_key *key = p->key;
    switch (key->alg_id) {
    case ALG_ID_ECDH: case ALG_ID_ECDH_P256: case ALG_ID_ECDH_P384: case ALG_ID_ECDH_P521:
    case ALG_ID_ECDSA: case ALG_ID_ECDSA_P256: case ALG_ID_ECDSA_P384: case ALG_ID_ECDSA_P521:
        return import_ecc(key, p->flags, p->buf, p->len);
    case ALG_ID_RSA: case ALG_ID_RSA_SIGN:
        return import_rsa(key, p->buf, p->len);
    default:
        bc_log("[BCRYPT] import: algorithm %u not supported\n", (unsigned)key->alg_id);
        return BC_STATUS_NOT_IMPLEMENTED;
    }
}

/* ---- generate ------------------------------------------------------------- */

static NTSTATUS bc_key_asymmetric_generate(void *args)
{
    struct bc_key *key = args;
    const br_ec_impl *ec;
    br_hmac_drbg_context drbg;
    br_ec_private_key sk;
    br_ec_public_key pk;
    unsigned char priv_buf[BR_EC_KBUF_PRIV_MAX_SIZE];
    unsigned char pub_buf[BR_EC_KBUF_PUB_MAX_SIZE];
    size_t priv_len, pub_len;
    uint32_t cb;
    struct bkey *k;
    int curve;

    if (!key) return BC_STATUS_INVALID_PARAMETER;
    switch (key->alg_id) {
    case ALG_ID_ECDH: case ALG_ID_ECDH_P256: case ALG_ID_ECDH_P384: case ALG_ID_ECDH_P521:
    case ALG_ID_ECDSA: case ALG_ID_ECDSA_P256: case ALG_ID_ECDSA_P384: case ALG_ID_ECDSA_P521:
        break;
    default:
        bc_log("[BCRYPT] generate: algorithm %u not supported\n", (unsigned)key->alg_id);
        return BC_STATUS_NOT_IMPLEMENTED;
    }

    curve = curve_from_key(key, 0);
    if (!curve) return BC_STATUS_INVALID_PARAMETER;
    cb = curve_coord_len(curve);
    ec = br_ec_get_default();
    if (!ec || !((ec->supported_curves >> curve) & 1)) return BC_STATUS_NOT_SUPPORTED;

    bc_init_drbg(&drbg);
    priv_len = br_ec_keygen(&drbg.vtable, ec, &sk, priv_buf, curve);
    if (!priv_len || priv_len > cb) {
        memset(priv_buf, 0, sizeof(priv_buf));
        return BC_STATUS_INTERNAL_ERROR;
    }
    if (curve == BR_EC_curve25519) {
        /* Clamp scalar in big-endian form (matching BearSSL api_mul) so exported d matches pk. */
        priv_buf[priv_len - 1] &= 0xF8;
        priv_buf[0] &= 0x7F;
        priv_buf[0] |= 0x40;
    }
    pub_len = br_ec_compute_pub(ec, &pk, pub_buf, &sk);
    if (!pub_len) {
        memset(priv_buf, 0, sizeof(priv_buf));
        return BC_STATUS_INTERNAL_ERROR;
    }

    k = (struct bkey *)ntdll_myos_zalloc(sizeof(*k));
    if (!k) {
        memset(priv_buf, 0, sizeof(priv_buf));
        return BC_STATUS_NO_MEMORY;
    }
    k->kind = BK_EC;
    k->curve = curve;
    k->q = (unsigned char *)ntdll_myos_memdup(pub_buf, pub_len);
    k->qlen = pub_len;
    k->d = (unsigned char *)ntdll_myos_zalloc(cb);
    k->dlen = cb;
    if (!k->q || !k->d) {
        memset(priv_buf, 0, sizeof(priv_buf));
        bkey_free(k);
        return BC_STATUS_NO_MEMORY;
    }
    /* Right-align big-endian scalar into cb bytes (zero-padded on the left if shorter). */
    memcpy(k->d + (cb - priv_len), priv_buf, priv_len);
    memset(priv_buf, 0, sizeof(priv_buf));

    bkey_free(bkey_of(key));
    key->private[0] = (uint64_t)(uintptr_t)k;
    return BC_STATUS_SUCCESS;
}

/* ---- export --------------------------------------------------------------- */

static uint32_t ecc_blob_magic(struct bc_key *key, int curve, int is_pub)
{
    int ecdh = (key->alg_id == ALG_ID_ECDH || key->alg_id == ALG_ID_ECDH_P256 ||
                key->alg_id == ALG_ID_ECDH_P384 || key->alg_id == ALG_ID_ECDH_P521);
    if (curve == BR_EC_curve25519)
        return is_pub ? 0x504b4345u /* ECKP */ : 0x564b4345u /* ECKV */;
    switch (curve) {
    case BR_EC_secp256r1:
        if (ecdh) return is_pub ? 0x314b4345u : 0x324b4345u;
        return is_pub ? 0x31534345u : 0x32534345u;
    case BR_EC_secp384r1:
        if (ecdh) return is_pub ? 0x334b4345u : 0x344b4345u;
        return is_pub ? 0x33534345u : 0x34534345u;
    default:
        if (ecdh) return is_pub ? 0x354b4345u : 0x364b4345u;
        return is_pub ? 0x35534345u : 0x36534345u;
    }
}

static NTSTATUS bc_key_asymmetric_export(void *args)
{
    struct key_asymmetric_export_params *p = args;
    struct bkey *k = bkey_of(p->key);
    int is_pub = (p->flags & KEY_EXPORT_FLAG_PUBLIC) != 0;
    if (!k) return BC_STATUS_INVALID_PARAMETER;

    if (k->kind == BK_RSA) {
        uint32_t hdr[6];
        uint32_t need;
        if (!is_pub) return BC_STATUS_NOT_IMPLEMENTED;
        need = 24 + (uint32_t)k->elen + (uint32_t)k->nlen;
        *p->ret_len = need;
        if (!p->buf) return BC_STATUS_SUCCESS;
        if (p->len < need) return BC_STATUS_BUFFER_TOO_SMALL;
        hdr[0] = 0x31415352; hdr[1] = p->key->u.a.bitlen ? p->key->u.a.bitlen : (uint32_t)k->nlen * 8;
        hdr[2] = (uint32_t)k->elen; hdr[3] = (uint32_t)k->nlen; hdr[4] = 0; hdr[5] = 0;
        memcpy(p->buf, hdr, 24);
        memcpy(p->buf + 24, k->e, k->elen);
        memcpy(p->buf + 24 + k->elen, k->n, k->nlen);
        return BC_STATUS_SUCCESS;
    } else {
        uint32_t cb = curve_coord_len(k->curve);
        uint32_t need;
        uint32_t magic;
        if (!cb) return BC_STATUS_INVALID_PARAMETER;
        if (!is_pub && !k->d) return BC_STATUS_INVALID_PARAMETER;
        need = 8 + (is_pub ? 2 * cb : 3 * cb);
        magic = ecc_blob_magic(p->key, k->curve, is_pub);
        *p->ret_len = need;
        if (!p->buf) return BC_STATUS_SUCCESS;
        if (p->len < need) return BC_STATUS_BUFFER_TOO_SMALL;
        memcpy(p->buf, &magic, 4);
        memcpy(p->buf + 4, &cb, 4);
        if (k->curve == BR_EC_curve25519) {
            memcpy(p->buf + 8, k->q, 32);
            memset(p->buf + 8 + 32, 0, 32);
            if (!is_pub) bc_reverse_copy(p->buf + 8 + 64, k->d, 32);
        } else {
            memcpy(p->buf + 8, k->q + 1, 2 * cb);
            if (!is_pub) memcpy(p->buf + 8 + 2 * cb, k->d, cb);
        }
        return BC_STATUS_SUCCESS;
    }
}

/* ---- derive_key (ECDH secret agreement) ----------------------------------- */

static NTSTATUS bc_key_asymmetric_derive_key(void *args)
{
    struct key_asymmetric_derive_key_params *p = args;
    struct bkey *priv = p && p->privkey ? bkey_of(p->privkey) : NULL;
    struct bkey *pub  = p && p->pubkey  ? bkey_of(p->pubkey)  : NULL;
    const br_ec_impl *ec;
    unsigned char pt[BR_EC_KBUF_PUB_MAX_SIZE];
    size_t xoff = 0, xlen = 0;

    if (!priv || !pub || priv->kind != BK_EC || pub->kind != BK_EC)
        return BC_STATUS_INVALID_PARAMETER;
    if (!priv->d || !pub->q || priv->curve != pub->curve || pub->qlen > sizeof(pt))
        return BC_STATUS_INVALID_PARAMETER;

    ec = br_ec_get_default();
    if (!ec || !((ec->supported_curves >> priv->curve) & 1))
        return BC_STATUS_NOT_SUPPORTED;

    memcpy(pt, pub->q, pub->qlen);
    if (!ec->mul(pt, pub->qlen, priv->d, priv->dlen, priv->curve)) {
        memset(pt, 0, sizeof(pt));
        return BC_STATUS_INTERNAL_ERROR;
    }

    xoff = ec->xoff(priv->curve, &xlen);
    *p->ret_len = (uint32_t)xlen;
    if (p->output) {
        if (p->output_len < xlen) {
            memset(pt, 0, sizeof(pt));
            return BC_STATUS_BUFFER_TOO_SMALL;
        }
        memcpy(p->output, pt + xoff, xlen);
    }
    memset(pt, 0, sizeof(pt));
    return BC_STATUS_SUCCESS;
}

/* ---- sign (ECDSA) --------------------------------------------------------- */

static NTSTATUS bc_key_asymmetric_sign(void *args)
{
    struct key_asymmetric_sign_params *p = args;
    struct bkey *k = p && p->key ? bkey_of(p->key) : NULL;
    const br_ec_impl *ec;
    const br_hash_class *hc;
    br_ec_private_key sk;
    unsigned char sig[132];
    uint32_t cb;
    size_t slen;

    if (!k) return BC_STATUS_INVALID_PARAMETER;
    if (k->kind != BK_EC || !k->d || k->curve == BR_EC_curve25519)
        return BC_STATUS_NOT_IMPLEMENTED;

    cb = curve_coord_len(k->curve);
    *p->ret_len = 2 * cb;
    if (!p->output) return BC_STATUS_SUCCESS;
    if (p->output_len < 2 * cb) return BC_STATUS_BUFFER_TOO_SMALL;

    switch (p->input_len) {
    case 20: hc = &br_sha1_vtable; break;
    case 32: hc = &br_sha256_vtable; break;
    case 48: hc = &br_sha384_vtable; break;
    case 64: hc = &br_sha512_vtable; break;
    default: hc = &br_sha256_vtable; break;
    }
    ec = br_ec_get_default();
    sk.curve = k->curve; sk.x = k->d; sk.xlen = k->dlen;
    slen = br_ecdsa_sign_raw_get_default()(ec, hc, p->input, &sk, sig);
    if (!slen || slen > sizeof(sig) || slen > p->output_len)
        return BC_STATUS_INTERNAL_ERROR;
    memcpy(p->output, sig, slen);
    *p->ret_len = (uint32_t)slen;
    return BC_STATUS_SUCCESS;
}

/* ---- duplicate / destroy -------------------------------------------------- */

static NTSTATUS bc_key_asymmetric_duplicate(void *args)
{
    struct key_asymmetric_duplicate_params *p = args;
    struct bkey *src = bkey_of(p->key_orig), *dst;
    p->key_copy->private[0] = 0;
    if (!src) return BC_STATUS_SUCCESS;
    dst = (struct bkey *)ntdll_myos_zalloc(sizeof(*dst));
    if (!dst) return BC_STATUS_NO_MEMORY;
    dst->kind = src->kind; dst->curve = src->curve;
    if (src->n) { dst->n = ntdll_myos_memdup(src->n, src->nlen); dst->nlen = src->nlen; }
    if (src->e) { dst->e = ntdll_myos_memdup(src->e, src->elen); dst->elen = src->elen; }
    if (src->q) { dst->q = ntdll_myos_memdup(src->q, src->qlen); dst->qlen = src->qlen; }
    if (src->d) { dst->d = ntdll_myos_memdup(src->d, src->dlen); dst->dlen = src->dlen; }
    p->key_copy->private[0] = (uint64_t)(uintptr_t)dst;
    return BC_STATUS_SUCCESS;
}

static NTSTATUS bc_key_asymmetric_destroy(void *args)
{
    struct bc_key *key = args;
    bkey_free(bkey_of(key));
    key->private[0] = 0;
    return BC_STATUS_SUCCESS;
}

/* ---- verify --------------------------------------------------------------- */

static int wide_equals(const uint16_t *w, const char *s)
{
    if (!w) return 0;
    while (*s && *w == (uint16_t)(unsigned char)*s) { s++; w++; }
    return !*s && !*w;
}

/* BearSSL ships no MD5 OID constant; DER of 1.2.840.113549.2.5, length-prefixed. */
static const unsigned char md5_hash_oid[] = { 0x08, 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x02, 0x05 };

static const unsigned char *hash_oid_from_algid(const uint16_t *id, const br_hash_class **hc)
{
    if (wide_equals(id, "SHA1"))   { if (hc) *hc = &br_sha1_vtable;   return BR_HASH_OID_SHA1; }
    if (wide_equals(id, "SHA256")) { if (hc) *hc = &br_sha256_vtable; return BR_HASH_OID_SHA256; }
    if (wide_equals(id, "SHA384")) { if (hc) *hc = &br_sha384_vtable; return BR_HASH_OID_SHA384; }
    if (wide_equals(id, "SHA512")) { if (hc) *hc = &br_sha512_vtable; return BR_HASH_OID_SHA512; }
    if (wide_equals(id, "MD5"))    { if (hc) *hc = &br_md5_vtable;    return md5_hash_oid; }
    return NULL;
}

static NTSTATUS bc_key_asymmetric_verify(void *args)
{
    struct key_asymmetric_verify_params *p = args;
    struct bkey *k = bkey_of(p->key);
    if (!k) return BC_STATUS_INVALID_PARAMETER;

    if (k->kind == BK_EC) {
        br_ec_public_key pk;
        pk.curve = k->curve; pk.q = k->q; pk.qlen = k->qlen;
        if (br_ecdsa_vrfy_raw_get_default()(br_ec_get_default(), p->hash, p->hash_len, &pk,
                                            p->signature, p->signature_len) == 1)
            return BC_STATUS_SUCCESS;
        return BC_STATUS_INVALID_SIGNATURE;
    }

    /* RSA */
    {
        br_rsa_public_key pk;
        pk.n = k->n; pk.nlen = k->nlen; pk.e = k->e; pk.elen = k->elen;

        if (p->flags & BCRYPT_PAD_PSS) {
            const uint16_t *algid = p->padding ? *(const uint16_t **)p->padding : NULL;
            uint32_t salt = p->padding ? *(uint32_t *)((unsigned char *)p->padding + 8) : 0;
            const br_hash_class *hc = NULL;
            if (!p->padding) return BC_STATUS_INVALID_PARAMETER;
            if (!hash_oid_from_algid(algid, &hc) || !hc) return BC_STATUS_NOT_SUPPORTED;
            if (br_rsa_pss_vrfy_get_default()(p->signature, p->signature_len, hc, hc, p->hash, salt, &pk) == 1)
                return BC_STATUS_SUCCESS;
            return BC_STATUS_INVALID_SIGNATURE;
        }
        if ((p->flags & BCRYPT_PAD_PKCS1) || p->flags == 0) {
            const uint16_t *algid = (p->padding) ? *(const uint16_t **)p->padding : NULL;
            const unsigned char *oid = algid ? hash_oid_from_algid(algid, NULL) : NULL;
            unsigned char out[64];
            if (algid && !oid) return BC_STATUS_NOT_SUPPORTED;
            if (p->hash_len > sizeof(out)) return BC_STATUS_INVALID_PARAMETER;
            if (br_rsa_pkcs1_vrfy_get_default()(p->signature, p->signature_len, oid, p->hash_len, &pk, out) != 1)
                return BC_STATUS_INVALID_SIGNATURE;
            if (memcmp(out, p->hash, p->hash_len) != 0) return BC_STATUS_INVALID_SIGNATURE;
            return BC_STATUS_SUCCESS;
        }
        return BC_STATUS_INVALID_PARAMETER;
    }
}

/* ---- unsupported groups --------------------------------------------------- */

static NTSTATUS bc_process_attach(void *args) { (void)args; return BC_STATUS_SUCCESS; }
static NTSTATUS bc_process_detach(void *args) { (void)args; return BC_STATUS_SUCCESS; }
static NTSTATUS bc_not_implemented(void *args) { (void)args; return BC_STATUS_NOT_IMPLEMENTED; }

/* ---- symmetric ciphers ---------------------------------------------------
 * AES (128/192/256) in CBC, ECB, CFB (8-bit feedback, what Windows calls
 * BCRYPT_CHAIN_MODE_CFB) and GCM, 3DES in CBC and ECB - BearSSL's constant-time
 * implementations.  bcrypt.dll drives it like upstream's gnutls.c: the cipher
 * state (key schedule + running vector) is made on first use from
 * key->u.s.secret / vector and thrown away by key_symmetric_vector_reset;
 * between resets consecutive calls continue the chain.  Without this every
 * BCryptEncrypt / BCryptDecrypt failed with STATUS_NOT_IMPLEMENTED (Office
 * encrypts its cache of cloud documents with AES-CBC and stopped with an
 * internal error when a OneDrive document was opened).
 * Not implemented: RC4, AES-CCM, 32-bit callers (no WoW64 conversion yet). */

struct bsym {
    int des;                               /* 0 AES, 1 3DES */
    unsigned block;                        /* 16 / 8 */
    br_aes_ct_cbcenc_keys aes_enc;
    br_aes_ct_cbcdec_keys aes_dec;
    br_aes_ct_ctr_keys aes_ctr;
    br_des_ct_cbcenc_keys des_enc;
    br_des_ct_cbcdec_keys des_dec;
    unsigned char iv[16];
    br_gcm_context gcm;
    int gcm_started;                       /* the nonce was set */
    int gcm_flipped;                       /* the additional data is closed */
};

static struct bsym *bsym_of(struct bc_key *key)
{
    return (struct bsym *)(uintptr_t)key->private[0];
}

static NTSTATUS bsym_get(struct bc_key *key, struct bsym **out)
{
    struct bc_key_symmetric *ks = &key->u.s;
    struct bsym *st = bsym_of(key);

    if (st) { *out = st; return BC_STATUS_SUCCESS; }
    if (!ks->secret) return BC_STATUS_INVALID_PARAMETER;
    if (key->alg_id == ALG_ID_AES) {
        if (ks->secret_len != 16 && ks->secret_len != 24 && ks->secret_len != 32)
            return BC_STATUS_NOT_SUPPORTED;
        if (ks->mode == BC_MODE_CCM) return BC_STATUS_NOT_SUPPORTED;
    } else if (key->alg_id == ALG_ID_3DES) {
        if (ks->secret_len != 24 && ks->secret_len != 16) return BC_STATUS_NOT_SUPPORTED;
        if (ks->mode != BC_MODE_CBC && ks->mode != BC_MODE_ECB) return BC_STATUS_NOT_SUPPORTED;
    } else
        return BC_STATUS_NOT_SUPPORTED;

    st = (struct bsym *)myos_alloc(sizeof(*st));
    if (!st) return BC_STATUS_NO_MEMORY;
    memset(st, 0, sizeof(*st));
    if (key->alg_id == ALG_ID_AES) {
        st->block = 16;
        br_aes_ct_cbcenc_init(&st->aes_enc, ks->secret, ks->secret_len);
        br_aes_ct_cbcdec_init(&st->aes_dec, ks->secret, ks->secret_len);
        if (ks->mode == BC_MODE_GCM) {
            br_aes_ct_ctr_init(&st->aes_ctr, ks->secret, ks->secret_len);
            br_gcm_init(&st->gcm, &st->aes_ctr.vtable, br_ghash_ctmul64);
            if (ks->vector && ks->vector_len) {
                br_gcm_reset(&st->gcm, ks->vector, ks->vector_len);
                st->gcm_started = 1;
            }
        }
    } else {
        st->des = 1;
        st->block = 8;
        br_des_ct_cbcenc_init(&st->des_enc, ks->secret, ks->secret_len);
        br_des_ct_cbcdec_init(&st->des_dec, ks->secret, ks->secret_len);
    }
    if (ks->mode != BC_MODE_GCM && ks->vector && ks->vector_len) {
        unsigned n = ks->vector_len < st->block ? ks->vector_len : st->block;
        memcpy(st->iv, ks->vector, n);
    }
    key->private[0] = (uint64_t)(uintptr_t)st;
    *out = st;
    return BC_STATUS_SUCCESS;
}

static void bsym_drop(struct bc_key *key)
{
    struct bsym *st = key ? bsym_of(key) : NULL;
    if (!st) return;
    memset(st, 0, sizeof(*st));            /* key schedules */
    myos_free(st);
    key->private[0] = 0;
}

static void bsym_enc_blocks(struct bsym *st, unsigned char *iv, unsigned char *data, size_t len)
{
    if (st->des) br_des_ct_cbcenc_run(&st->des_enc, iv, data, len);
    else br_aes_ct_cbcenc_run(&st->aes_enc, iv, data, len);
}

static void bsym_dec_blocks(struct bsym *st, unsigned char *iv, unsigned char *data, size_t len)
{
    if (st->des) br_des_ct_cbcdec_run(&st->des_dec, iv, data, len);
    else br_aes_ct_cbcdec_run(&st->aes_dec, iv, data, len);
}

static NTSTATUS bsym_crypt(const struct key_symmetric_crypt_params *p, int encrypt)
{
    struct bc_key *key = p->key;
    struct bsym *st;
    NTSTATUS status;
    unsigned len = p->input_len;

    if (!key) return BC_STATUS_INVALID_PARAMETER;
    if ((status = bsym_get(key, &st))) return status;
    if (p->output_len < len) return BC_STATUS_BUFFER_TOO_SMALL;
    if (!len) return BC_STATUS_SUCCESS;
    if (p->output != p->input) memmove(p->output, p->input, len);

    switch (key->u.s.mode) {
    case BC_MODE_GCM:
        if (!st->gcm_started) return BC_STATUS_INVALID_PARAMETER;
        if (!st->gcm_flipped) { br_gcm_flip(&st->gcm); st->gcm_flipped = 1; }
        br_gcm_run(&st->gcm, encrypt, p->output, len);
        return BC_STATUS_SUCCESS;
    case BC_MODE_CFB:                      /* 8-bit feedback */
        for (unsigned i = 0; i < len; i++) {
            unsigned char zero[16], t[16], c;
            memset(zero, 0, sizeof(zero));
            memcpy(t, st->iv, 16);
            bsym_enc_blocks(st, zero, t, 16);          /* t = E(vector) */
            c = encrypt ? (unsigned char)(p->output[i] ^ t[0]) : p->output[i];
            p->output[i] ^= t[0];
            memmove(st->iv, st->iv + 1, 15);
            st->iv[15] = c;
        }
        return BC_STATUS_SUCCESS;
    case BC_MODE_ECB:
        if (len % st->block) return BC_STATUS_INVALID_PARAMETER;
        for (unsigned off = 0; off < len; off += st->block) {
            unsigned char zero[16];
            memset(zero, 0, sizeof(zero));
            if (encrypt) bsym_enc_blocks(st, zero, p->output + off, st->block);
            else bsym_dec_blocks(st, zero, p->output + off, st->block);
        }
        return BC_STATUS_SUCCESS;
    case BC_MODE_CBC:
        if (len % st->block) return BC_STATUS_INVALID_PARAMETER;
        if (encrypt) bsym_enc_blocks(st, st->iv, p->output, len);
        else bsym_dec_blocks(st, st->iv, p->output, len);
        return BC_STATUS_SUCCESS;
    default:
        return BC_STATUS_NOT_SUPPORTED;
    }
}

static NTSTATUS bc_symmetric_encrypt(void *args) { return bsym_crypt(args, 1); }
static NTSTATUS bc_symmetric_decrypt(void *args) { return bsym_crypt(args, 0); }

static NTSTATUS bc_symmetric_set_auth_data(void *args)
{
    const struct key_symmetric_set_auth_data_params *p = args;
    struct bsym *st;
    NTSTATUS status;

    if (!p->auth_data) return BC_STATUS_SUCCESS;
    if ((status = bsym_get(p->key, &st))) return status;
    if (p->key->u.s.mode != BC_MODE_GCM || !st->gcm_started || st->gcm_flipped)
        return BC_STATUS_INVALID_PARAMETER;
    br_gcm_aad_inject(&st->gcm, p->auth_data, p->len);
    return BC_STATUS_SUCCESS;
}

static NTSTATUS bc_symmetric_get_tag(void *args)
{
    const struct key_symmetric_get_tag_params *p = args;
    struct bsym *st;
    NTSTATUS status;
    unsigned char tag[16];

    if ((status = bsym_get(p->key, &st))) return status;
    if (p->key->u.s.mode != BC_MODE_GCM || !st->gcm_started) return BC_STATUS_INVALID_PARAMETER;
    if (!st->gcm_flipped) { br_gcm_flip(&st->gcm); st->gcm_flipped = 1; }
    br_gcm_get_tag(&st->gcm, tag);
    memcpy(p->tag, tag, p->len < 16 ? p->len : 16);
    return BC_STATUS_SUCCESS;
}

static NTSTATUS bc_symmetric_destroy(void *args) { bsym_drop(args); return BC_STATUS_SUCCESS; }
static NTSTATUS bc_symmetric_vector_reset(void *args) { bsym_drop(args); return BC_STATUS_SUCCESS; }

/* ---- dispatch ------------------------------------------------------------- */

typedef NTSTATUS (*bc_unix_fn)(void *args);

static const bc_unix_fn bc_unix_funcs[unix_funcs_count] = {
    bc_process_attach,
    bc_process_detach,
    bc_symmetric_vector_reset,
    bc_symmetric_set_auth_data,
    bc_symmetric_encrypt,
    bc_symmetric_decrypt,
    bc_symmetric_get_tag,
    bc_symmetric_destroy,
    bc_key_asymmetric_generate,
    bc_not_implemented,          /* key_asymmetric_decrypt */
    bc_not_implemented,          /* key_asymmetric_encrypt */
    bc_key_asymmetric_duplicate,
    bc_key_asymmetric_sign,
    bc_key_asymmetric_verify,
    bc_key_asymmetric_destroy,
    bc_key_asymmetric_export,
    bc_key_asymmetric_import,
    bc_key_asymmetric_derive_key,
};

void *ntdll_bcrypt_unix_handle(void)
{
    return (void *)bc_unix_funcs;
}

int ntdll_bcrypt_module_is_bcrypt(void *module)
{
    return module && RtlFindExportedRoutineByName(module, "BCryptOpenAlgorithmProvider") &&
           RtlFindExportedRoutineByName(module, "BCryptVerifySignature");
}

NTSTATUS ntdll_bcrypt_unix_call(unsigned int code, void *args)
{
    if (code >= unix_funcs_count) return BC_STATUS_NOT_IMPLEMENTED;
    return bc_unix_funcs[code](args);
}
