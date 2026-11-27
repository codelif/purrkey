#include "crypto.h"

#include <string.h>

#include "mbedtls/aes.h"
#include "mbedtls/asn1write.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/ecdh.h"
#include "mbedtls/ecdsa.h"
#include "mbedtls/entropy.h"
#include "mbedtls/hkdf.h"
#include "mbedtls/md.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/sha256.h"

static mbedtls_entropy_context ent;
static mbedtls_ctr_drbg_context drbg;
static mbedtls_ecp_group grp;

void cr_init(void) {
    mbedtls_entropy_init(&ent);
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &ent, (const uint8_t *)"purrkey", 7);
    mbedtls_ecp_group_init(&grp);
    mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1);
}

void cr_random(void *out, size_t n) { mbedtls_ctr_drbg_random(&drbg, out, n); }

void cr_sha256(const void *d, size_t n, uint8_t out[32]) { mbedtls_sha256(d, n, out, 0); }

void cr_hmac2(const uint8_t *key, size_t kn, const void *a, size_t an, const void *b, size_t bn, uint8_t out[32]) {
    mbedtls_md_context_t c;
    mbedtls_md_init(&c);
    mbedtls_md_setup(&c, mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), 1);
    mbedtls_md_hmac_starts(&c, key, kn);
    mbedtls_md_hmac_update(&c, a, an);
    if (bn)
        mbedtls_md_hmac_update(&c, b, bn);
    mbedtls_md_hmac_finish(&c, out);
    mbedtls_md_free(&c);
}

void cr_hmac(const uint8_t *key, size_t kn, const void *d, size_t n, uint8_t out[32]) { cr_hmac2(key, kn, d, n, NULL, 0, out); }

static bool pub_of(const mbedtls_mpi *d, uint8_t pub[64]) {
    mbedtls_ecp_point q;
    mbedtls_ecp_point_init(&q);
    uint8_t raw[65];
    size_t n;
    bool ok = !mbedtls_ecp_mul(&grp, &q, d, &grp.G, mbedtls_ctr_drbg_random, &drbg) &&
              !mbedtls_ecp_point_write_binary(&grp, &q, MBEDTLS_ECP_PF_UNCOMPRESSED, &n, raw, sizeof raw) && n == 65;
    if (ok)
        memcpy(pub, raw + 1, 64);
    mbedtls_ecp_point_free(&q);
    return ok;
}

bool cr_p256_from_seed(const uint8_t seed[32], uint8_t priv[32], uint8_t pub[64]) {
    mbedtls_mpi d;
    mbedtls_mpi_init(&d);
    uint8_t s[32];
    memcpy(s, seed, 32);
    bool ok = false;
    for (uint8_t ctr = 0; ctr < 16 && !ok; ctr++) {
        mbedtls_mpi_read_binary(&d, s, 32);
        if (!mbedtls_ecp_check_privkey(&grp, &d)) {
            ok = true;
            break;
        }
        cr_hmac(s, 32, &ctr, 1, s);
    }
    if (ok) {
        mbedtls_mpi_write_binary(&d, priv, 32);
        ok = !pub || pub_of(&d, pub);
    }
    mbedtls_mpi_free(&d);
    cr_wipe(s, sizeof s);
    return ok;
}

bool cr_p256_new(uint8_t priv[32], uint8_t pub[64]) {
    uint8_t seed[32];
    cr_random(seed, 32);
    bool ok = cr_p256_from_seed(seed, priv, pub);
    cr_wipe(seed, 32);
    return ok;
}

size_t cr_p256_sign(const uint8_t priv[32], const uint8_t hash[32], uint8_t *der, size_t cap) {
    mbedtls_mpi d, r, s;
    mbedtls_mpi_init(&d), mbedtls_mpi_init(&r), mbedtls_mpi_init(&s);
    size_t n = 0;
    mbedtls_mpi_read_binary(&d, priv, 32);
    if (!mbedtls_ecdsa_sign(&grp, &r, &s, &d, hash, 32, mbedtls_ctr_drbg_random, &drbg)) {
        uint8_t buf[80], *p = buf + sizeof buf;
        size_t len = 0;
        int k;
        if ((k = mbedtls_asn1_write_mpi(&p, buf, &s)) > 0)
            len += k;
        if ((k = mbedtls_asn1_write_mpi(&p, buf, &r)) > 0)
            len += k;
        if ((k = mbedtls_asn1_write_len(&p, buf, len)) > 0)
            len += k;
        if ((k = mbedtls_asn1_write_tag(&p, buf, MBEDTLS_ASN1_CONSTRUCTED | MBEDTLS_ASN1_SEQUENCE)) > 0)
            len += k;
        if (len <= cap) {
            memcpy(der, p, len);
            n = len;
        }
    }
    mbedtls_mpi_free(&d), mbedtls_mpi_free(&r), mbedtls_mpi_free(&s);
    return n;
}

bool cr_p256_ecdh(const uint8_t priv[32], const uint8_t peer[64], uint8_t z[32]) {
    mbedtls_mpi d, zz;
    mbedtls_ecp_point q;
    mbedtls_mpi_init(&d), mbedtls_mpi_init(&zz), mbedtls_ecp_point_init(&q);
    uint8_t raw[65] = {4};
    memcpy(raw + 1, peer, 64);
    mbedtls_mpi_read_binary(&d, priv, 32);
    bool ok = !mbedtls_ecp_point_read_binary(&grp, &q, raw, 65) && !mbedtls_ecp_check_pubkey(&grp, &q) &&
              !mbedtls_ecdh_compute_shared(&grp, &zz, &q, &d, mbedtls_ctr_drbg_random, &drbg) &&
              !mbedtls_mpi_write_binary(&zz, z, 32);
    mbedtls_mpi_free(&d), mbedtls_mpi_free(&zz), mbedtls_ecp_point_free(&q);
    return ok;
}

bool cr_hkdf(const uint8_t *ikm, size_t n, const char *info, uint8_t out[32]) {
    static const uint8_t salt[32];
    return !mbedtls_hkdf(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), salt, 32, ikm, n, (const uint8_t *)info,
                         strlen(info), out, 32);
}

bool cr_aes_cbc(bool enc, const uint8_t key[32], const uint8_t iv[16], const uint8_t *in, size_t n, uint8_t *out) {
    if (n % 16)
        return false;
    mbedtls_aes_context c;
    mbedtls_aes_init(&c);
    uint8_t v[16];
    memcpy(v, iv, 16);
    bool ok = !(enc ? mbedtls_aes_setkey_enc(&c, key, 256) : mbedtls_aes_setkey_dec(&c, key, 256)) &&
              !mbedtls_aes_crypt_cbc(&c, enc ? MBEDTLS_AES_ENCRYPT : MBEDTLS_AES_DECRYPT, n, v, in, out);
    mbedtls_aes_free(&c);
    return ok;
}

void cr_aes_ctr(const uint8_t key[32], uint32_t ctr, const uint8_t *in, size_t n, uint8_t *out) {
    mbedtls_aes_context a;
    mbedtls_aes_init(&a);
    mbedtls_aes_setkey_enc(&a, key, 256);
    uint8_t blk[16], ks[16];
    for (size_t off = 0; off < n; off += 16, ctr++) {
        memset(blk, 0, 12);
        blk[12] = ctr >> 24, blk[13] = ctr >> 16, blk[14] = ctr >> 8, blk[15] = ctr;
        mbedtls_aes_crypt_ecb(&a, MBEDTLS_AES_ENCRYPT, blk, ks);
        for (size_t k = 0; k < 16 && off + k < n; k++)
            out[off + k] = in[off + k] ^ ks[k];
    }
    mbedtls_platform_zeroize(ks, 16);
    mbedtls_aes_free(&a);
}

bool cr_eq(const void *a, const void *b, size_t n) {
    const volatile uint8_t *x = a, *y = b;
    uint8_t d = 0;
    for (size_t i = 0; i < n; i++)
        d |= x[i] ^ y[i];
    return !d;
}

void cr_wipe(void *p, size_t n) { mbedtls_platform_zeroize(p, n); }

uint32_t cr_crc32(const void *d, size_t n) {
    const uint8_t *p = d;
    uint32_t k = ~0u;
    while (n--) {
        k ^= *p++;
        for (int i = 0; i < 8; i++)
            k = k >> 1 ^ (0xedb88320u & -(k & 1));
    }
    return ~k;
}
