#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void cr_init(void);
void cr_random(void *out, size_t n);
void cr_sha256(const void *d, size_t n, uint8_t out[32]);
void cr_hmac(const uint8_t *key, size_t kn, const void *d, size_t n, uint8_t out[32]);
void cr_hmac2(const uint8_t *key, size_t kn, const void *a, size_t an, const void *b, size_t bn, uint8_t out[32]);
bool cr_p256_from_seed(const uint8_t seed[32], uint8_t priv[32], uint8_t pub[64]);
bool cr_p256_new(uint8_t priv[32], uint8_t pub[64]);
size_t cr_p256_sign(const uint8_t priv[32], const uint8_t hash[32], uint8_t *der, size_t cap);
bool cr_p256_ecdh(const uint8_t priv[32], const uint8_t peer[64], uint8_t z[32]);
bool cr_hkdf(const uint8_t *ikm, size_t n, const char *info, uint8_t out[32]);
bool cr_aes_cbc(bool enc, const uint8_t key[32], const uint8_t iv[16], const uint8_t *in, size_t n, uint8_t *out);
void cr_aes_ctr(const uint8_t key[32], uint32_t ctr, const uint8_t *in, size_t n, uint8_t *out);
bool cr_eq(const void *a, const void *b, size_t n);
void cr_wipe(void *p, size_t n);
uint32_t cr_crc32(const void *d, size_t n);
