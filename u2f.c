#include <string.h>

#include "crypto.h"
#include "hid.h"
#include "pico/time.h"
#include "proto.h"
#include "store.h"

void ctap_ask_start(uint8_t kind);
uint8_t ctap_ask_result(void);
void ctap_ask_cancel(void);
bool ctap_check_id(const uint8_t *id, size_t n, const uint8_t rp_hash[32]);
void ctap_make_id(uint8_t id[CRED_ID_LEN], const uint8_t rp_hash[32]);
bool ctap_cred_key(const uint8_t *id, const uint8_t rp_hash[32], uint8_t priv[32], uint8_t pub[64]);

enum { SW_OK = 0x9000, SW_COND = 0x6985, SW_WRONG_DATA = 0x6a80, SW_WRONG_LEN = 0x6700, SW_INS = 0x6d00, SW_CLA = 0x6e00 };

static const uint8_t tbs_head[] = {
    0x30, 0x81, 0xb9, 0xa0, 0x03, 0x02, 0x01, 0x02, 0x02, 0x01, 0x01, 0x30, 0x0a, 0x06, 0x08, 0x2a, 0x86, 0x48, 0xce,
    0x3d, 0x04, 0x03, 0x02, 0x30, 0x12, 0x31, 0x10, 0x30, 0x0e, 0x06, 0x03, 0x55, 0x04, 0x03, 0x0c, 0x07, 'p', 'u',
    'r', 'r', 'k', 'e', 'y', 0x30, 0x20, 0x17, 0x0d, '2', '0', '0', '1', '0', '1', '0', '0', '0', '0', '0', '0', 'Z',
    0x18, 0x0f, '9', '9', '9', '9', '1', '2', '3', '1', '2', '3', '5', '9', '5', '9', 'Z', 0x30, 0x12, 0x31, 0x10,
    0x30, 0x0e, 0x06, 0x03, 0x55, 0x04, 0x03, 0x0c, 0x07, 'p', 'u', 'r', 'r', 'k', 'e', 'y', 0x30, 0x59, 0x30, 0x13,
    0x06, 0x07, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01, 0x06, 0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07,
    0x03, 0x42, 0x00, 0x04,
};
static const uint8_t sig_alg[] = {0x30, 0x0a, 0x06, 0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x03, 0x02};

static uint8_t att_priv[32];
static uint8_t cert[300];
static size_t cert_n;

static void make_cert(void) {
    uint8_t seed[32], pub[64], tbs[sizeof tbs_head + 64], h[32], sig[80];
    cr_sha256("purrkey u2f attestation", 23, seed);
    cr_p256_from_seed(seed, att_priv, pub);
    memcpy(tbs, tbs_head, sizeof tbs_head);
    memcpy(tbs + sizeof tbs_head, pub, 64);
    cr_sha256(tbs, sizeof tbs, h);
    size_t sn = cr_p256_sign(att_priv, h, sig, sizeof sig);
    size_t body = sizeof tbs + sizeof sig_alg + 3 + sn;
    uint8_t *p = cert;
    *p++ = 0x30, *p++ = 0x82, *p++ = body >> 8, *p++ = body;
    memcpy(p, tbs, sizeof tbs), p += sizeof tbs;
    memcpy(p, sig_alg, sizeof sig_alg), p += sizeof sig_alg;
    *p++ = 0x03, *p++ = sn + 1, *p++ = 0;
    memcpy(p, sig, sn), p += sn;
    cert_n = p - cert;
}

static struct {
    bool on, ok;
    uint8_t ins, key[32];
    uint64_t poll, ok_at;
} up;

static bool presence(uint8_t ins, const uint8_t key[32]) {
    uint64_t now = time_us_64();
    if (up.ok && up.ins == ins && !memcmp(up.key, key, 32) && now - up.ok_at < 10000000) {
        up.ok = false;
        return true;
    }
    if (up.on && (up.ins != ins || memcmp(up.key, key, 32))) {
        ctap_ask_cancel();
        up.on = false;
    }
    if (!up.on) {
        up.on = true, up.ok = false, up.ins = ins;
        memcpy(up.key, key, 32);
        ctap_ask_start(PK_PASSKEY);
    }
    up.poll = now;
    return false;
}

void u2f_tick(void) {
    if (!up.on)
        return;
    uint8_t r = ctap_ask_result();
    if (r) {
        up.on = false;
        up.ok = r == PR_APPROVE;
        up.ok_at = time_us_64();
    } else if (time_us_64() - up.poll > 3000000) {
        ctap_ask_cancel();
        up.on = false;
    }
}

static uint8_t out[1024];

static void sw(size_t n, uint16_t code) {
    out[n] = code >> 8, out[n + 1] = code;
    hid_reply(HID_MSG, out, n + 2);
}

static void reg(const uint8_t *d, size_t n) {
    if (n != 64)
        return sw(0, SW_WRONG_LEN);
    const uint8_t *chal = d, *app = d + 32;
    if (!presence(1, app))
        return sw(0, SW_COND);
    if (!cert_n)
        make_cert();
    uint8_t id[CRED_ID_LEN], priv[32], pub[64], h[32], sig[80];
    ctap_make_id(id, app);
    if (!ctap_cred_key(id, app, priv, pub))
        return sw(0, SW_WRONG_DATA);
    cr_wipe(priv, 32);
    uint8_t m[1 + 32 + 32 + CRED_ID_LEN + 65], *p = m;
    *p++ = 0;
    memcpy(p, app, 32), p += 32;
    memcpy(p, chal, 32), p += 32;
    memcpy(p, id, CRED_ID_LEN), p += CRED_ID_LEN;
    *p++ = 4;
    memcpy(p, pub, 64);
    cr_sha256(m, sizeof m, h);
    size_t sn = cr_p256_sign(att_priv, h, sig, sizeof sig);
    if (!sn)
        return sw(0, SW_WRONG_DATA);
    p = out;
    *p++ = 5, *p++ = 4;
    memcpy(p, pub, 64), p += 64;
    *p++ = CRED_ID_LEN;
    memcpy(p, id, CRED_ID_LEN), p += CRED_ID_LEN;
    memcpy(p, cert, cert_n), p += cert_n;
    memcpy(p, sig, sn), p += sn;
    sw(p - out, SW_OK);
}

static void auth(uint8_t p1, const uint8_t *d, size_t n) {
    if (n < 65 || n != 65u + d[64])
        return sw(0, SW_WRONG_LEN);
    const uint8_t *chal = d, *app = d + 32, *id = d + 65;
    if (!ctap_check_id(id, d[64], app) || (id[17] & 3) >= 3)
        return sw(0, SW_WRONG_DATA);
    if (p1 == 7)
        return sw(0, SW_COND);
    uint8_t flags = 0;
    if (p1 == 3) {
        if (!presence(2, app))
            return sw(0, SW_COND);
        flags = 1;
    } else if (p1 != 8) {
        return sw(0, SW_WRONG_DATA);
    }
    uint8_t priv[32], h[32], sig[80], m[32 + 1 + 4 + 32];
    if (!ctap_cred_key(id, app, priv, NULL))
        return sw(0, SW_WRONG_DATA);
    memcpy(m, app, 32);
    m[32] = flags;
    memset(m + 33, 0, 4);
    memcpy(m + 37, chal, 32);
    cr_sha256(m, sizeof m, h);
    size_t sn = cr_p256_sign(priv, h, sig, sizeof sig);
    cr_wipe(priv, 32);
    if (!sn)
        return sw(0, SW_WRONG_DATA);
    out[0] = flags;
    memset(out + 1, 0, 4);
    memcpy(out + 5, sig, sn);
    sw(5 + sn, SW_OK);
}

void u2f_msg(const uint8_t *d, size_t n) {
    if (n < 4)
        return sw(0, SW_WRONG_LEN);
    if (d[0])
        return sw(0, SW_CLA);
    uint8_t ins = d[1], p1 = d[2];
    const uint8_t *body = d + 4;
    size_t bn = 0;
    if (n >= 7) {
        if (d[4] == 0) {
            bn = d[5] << 8 | d[6];
            body = d + 7;
        } else {
            bn = d[4];
            body = d + 5;
        }
        if ((size_t)(body - d) + bn > n)
            return sw(0, SW_WRONG_LEN);
    } else if (n == 5) {
        bn = 0;
    }
    switch (ins) {
    case 1:
        return reg(body, bn);
    case 2:
        return auth(p1, body, bn);
    case 3:
        memcpy(out, "U2F_V2", 6);
        return sw(6, SW_OK);
    }
    sw(0, SW_INS);
}
