#include "pgp.h"

#include <string.h>

#include "bootsel.h"
#include "cat.h"
#include "ccid.h"
#include "crypto.h"
#include "ctap.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "monocypher-ed25519.h"
#include "monocypher.h"
#include "pico/time.h"
#include "pico/unique_id.h"
#include "prompt.h"
#include "proto.h"

#define SEC FLASH_SECTOR_SIZE
#define BASE (PICO_FLASH_SIZE_BYTES - SEC - 256 * 1024 - 2 * SEC)
#define MAGIC 0x67706b70u
#define KDF_BLOCKS 128
_Static_assert(KDF_BLOCKS * 1024 <= FB_LEND_SIZE, "kdf work area must fit the borrowed framebuffers");
#ifndef KDF_PASSES
#define KDF_PASSES 120
#endif
#define TRIES 3
#define ASK_S 60.f
#define TE_US 1000000

enum {
    SW_OK = 0x9000,
    SW_TERMINATED = 0x6285,
    SW_MEMORY = 0x6581,
    SW_LEN = 0x6700,
    SW_SECURITY = 0x6982,
    SW_BLOCKED = 0x6983,
    SW_CONDITIONS = 0x6985,
    SW_DATA = 0x6a80,
    SW_NO_FILE = 0x6a82,
    SW_P1P2 = 0x6a86,
    SW_NO_REF = 0x6a88,
    SW_INS = 0x6d00,
    SW_CLA = 0x6e00,
    SW_UNKNOWN = 0x6f00,
};

enum { OP_NONE, OP_SIGN, OP_GEN, OP_RESET, OP_UNBLOCK };

typedef struct {
    uint32_t magic, seq;
    uint8_t terminated, multi, tries1, tries3;
    uint8_t def1, def3, len1, len3;
    uint8_t key, sex, name_len, lang_len;
    uint8_t url_len, login_len, pad[2];
    uint32_t counter;
    uint8_t salt[16];
    uint8_t ver1[32], pub1[32], ver3[32];
    uint8_t pub[32], eph[32], ct[32], mac[16];
    uint8_t fp[3][20], cafp[3][20], date[3][4];
    uint8_t name[39], lang[8], url[128], login[64];
    uint32_t crc;
} card_t;

#define PAGES ((sizeof(card_t) + FLASH_PAGE_SIZE - 1) / FLASH_PAGE_SIZE * FLASH_PAGE_SIZE)

static const uint8_t hist[10] = {0x00, 0x31, 0x84, 0x73, 0x80, 0x01, 0x80, 0x00, 0x90, 0x00};
static const uint8_t extcaps[10] = {0x54, 0, 0, 0x80, 0, 0, 0, 0xff, 0, 0};
static const uint8_t attr_ed[10] = {0x16, 0x2b, 0x06, 0x01, 0x04, 0x01, 0xda, 0x47, 0x0f, 0x01};
static const uint8_t attr_cv[11] = {0x12, 0x2b, 0x06, 0x01, 0x04, 0x01, 0x97, 0x55, 0x01, 0x05, 0x01};
static const uint8_t uif[2] = {0x02, 0x20};
static const uint8_t nonce[24];

static card_t c;
static int cur;
static uint8_t aid[16], atr[21];
static bool powered, ok81, ok82, ok3;
static uint8_t sk1[32];

static uint8_t msg[CCID_MAX], out[CCID_MAX];
static uint8_t seq;
static uint8_t chain[1024];
static size_t chain_len;
static uint8_t res[640];
static size_t res_len, res_off, res_le;

static uint8_t op, op_data[128];
static size_t op_len;
static uint64_t te_at;

static struct {
    volatile uint16_t id;
    volatile uint8_t kind, req, cancel, result;
    volatile uint32_t hold;
} box;

static uint32_t crc32(const void *d, size_t n) {
    const uint8_t *p = d;
    uint32_t k = ~0u;
    while (n--) {
        k ^= *p++;
        for (int i = 0; i < 8; i++)
            k = k >> 1 ^ (0xedb88320u & -(k & 1));
    }
    return ~k;
}

static const card_t *at(int s) { return (const card_t *)(XIP_BASE + BASE + s * SEC); }

static bool valid(const card_t *k) { return k->magic == MAGIC && k->crc == crc32(k, offsetof(card_t, crc)); }

static void save(void) {
    static uint8_t pg[PAGES];
    c.magic = MAGIC;
    c.seq++;
    c.crc = crc32(&c, offsetof(card_t, crc));
    memset(pg, 0xff, sizeof pg);
    memcpy(pg, &c, sizeof c);
    int s = cur ^ 1;
    bootsel_block();
    uint32_t irq = save_and_disable_interrupts();
    flash_range_erase(BASE + s * SEC, SEC);
    flash_range_program(BASE + s * SEC, pg, sizeof pg);
    restore_interrupts(irq);
    bootsel_unblock();
    cur = s;
}

static void logout(void) {
    ok81 = ok82 = ok3 = false;
    cr_wipe(sk1, sizeof sk1);
}

static void factory(void) {
    uint32_t s = c.seq;
    cr_wipe(&c, sizeof c);
    c.seq = s;
    c.multi = 1;
    c.tries1 = c.tries3 = TRIES;
    c.def1 = c.def3 = 1;
    c.len1 = 6;
    c.len3 = 8;
    c.sex = 0x39;
    cr_random(c.salt, sizeof c.salt);
    logout();
}

static void te(void) {
    out[0] = 0x80;
    memset(out + 1, 0, 9);
    out[6] = seq;
    out[7] = 0x80;
    out[8] = 1;
    ccid_send(out, CCID_HDR, false);
    te_at = time_us_64();
}

static bool kdf(const uint8_t *pin, size_t n, uint8_t ref, uint8_t o[64]) {
    void *w = fb_borrow();
    te();
    uint8_t salt[17];
    memcpy(salt, c.salt, 16);
    salt[16] = ref;
    crypto_argon2_config cfg = {CRYPTO_ARGON2_ID, KDF_BLOCKS, KDF_PASSES, 1};
    crypto_argon2_inputs in = {pin, salt, n, sizeof salt};
    crypto_argon2_extras ex = {0};
    bootsel_block();
    crypto_argon2(o, 64, w, cfg, in, ex);
    bootsel_unblock();
    cr_wipe(w, KDF_BLOCKS * 1024);
    fb_return();
    return true;
}

static void kek(const uint8_t sh[32], uint8_t k[32]) {
    uint8_t b[96];
    memcpy(b, sh, 32);
    memcpy(b + 32, c.eph, 32);
    memcpy(b + 64, c.pub1, 32);
    crypto_blake2b(k, 32, b, sizeof b);
    cr_wipe(b, sizeof b);
}

static void seal(const uint8_t seed[32]) {
    uint8_t e[32], sh[32], k[32];
    cr_random(e, 32);
    bootsel_block();
    crypto_x25519_public_key(c.eph, e);
    crypto_x25519(sh, e, c.pub1);
    kek(sh, k);
    crypto_aead_lock(c.ct, c.mac, k, nonce, c.pub, 32, seed, 32);
    bootsel_unblock();
    cr_wipe(e, 32);
    cr_wipe(sh, 32);
    cr_wipe(k, 32);
}

static bool unseal(const uint8_t sk[32], uint8_t seed[32]) {
    uint8_t sh[32], k[32];
    bootsel_block();
    crypto_x25519(sh, sk, c.eph);
    kek(sh, k);
    bool r = crypto_aead_unlock(seed, c.mac, k, nonce, c.pub, 32, c.ct, 32) == 0;
    bootsel_unblock();
    cr_wipe(sh, 32);
    cr_wipe(k, 32);
    return r;
}

static void drop_key(void) {
    c.key = 0;
    c.counter = 0;
    memset(c.pub, 0, sizeof c.pub);
    memset(c.eph, 0, sizeof c.eph);
    memset(c.ct, 0, sizeof c.ct);
    memset(c.mac, 0, sizeof c.mac);
    memset(c.fp[0], 0, 20);
    memset(c.date[0], 0, 4);
}

static uint16_t check_pin(int ref, const uint8_t *pin, size_t n, uint8_t sk[32]) {
    uint8_t *tries = ref == 3 ? &c.tries3 : &c.tries1;
    if (!*tries)
        return SW_BLOCKED;
    (*tries)--;
    save();
    bool good;
    if (ref == 3 ? c.def3 : c.def1) {
        const char *d = ref == 3 ? "12345678" : "123456";
        good = n == strlen(d) && cr_eq(pin, d, n);
    } else {
        uint8_t o[64];
        if (!kdf(pin, n, ref, o)) {
            (*tries)++;
            save();
            return SW_MEMORY;
        }
        good = cr_eq(o, ref == 3 ? c.ver3 : c.ver1, 32);
        if (good && sk)
            memcpy(sk, o + 32, 32);
        cr_wipe(o, sizeof o);
    }
    if (!good)
        return 0x63c0 | *tries;
    *tries = TRIES;
    save();
    return SW_OK;
}

static bool set_pin1(const uint8_t *pin, size_t n) {
    uint8_t o[64];
    if (!kdf(pin, n, 1, o))
        return false;
    memcpy(c.ver1, o, 32);
    bootsel_block();
    crypto_x25519_public_key(c.pub1, o + 32);
    bootsel_unblock();
    cr_wipe(o, sizeof o);
    c.len1 = n;
    c.def1 = 0;
    return true;
}

static uint8_t *put_len(uint8_t *p, size_t n) {
    if (n >= 256)
        *p++ = 0x82, *p++ = n >> 8;
    else if (n >= 128)
        *p++ = 0x81;
    *p++ = n;
    return p;
}

static uint8_t *tlv(uint8_t *p, uint16_t tag, const void *d, size_t n) {
    if (tag > 0xff)
        *p++ = tag >> 8;
    *p++ = tag;
    p = put_len(p, n);
    memmove(p, d, n);
    return p + n;
}

static uint8_t *wrap(uint8_t *start, uint8_t *end, uint16_t tag) {
    static uint8_t t[320];
    size_t n = end - start;
    memcpy(t, start, n);
    return tlv(start, tag, t, n);
}

static uint8_t *pw_status(uint8_t *p) {
    uint8_t s[7] = {c.multi, 0x7f, 0x7f, 0x7f, c.tries1, 0, c.tries3};
    memcpy(p, s, 7);
    return p + 7;
}

static uint8_t *keyinfo(uint8_t *p) {
    uint8_t s[6] = {1, c.key, 2, 0, 3, 0};
    memcpy(p, s, 6);
    return p + 6;
}

static uint8_t *pubkey(uint8_t *p) {
    uint8_t *s = p;
    p = tlv(p, 0x86, c.pub, 32);
    return wrap(s, p, 0x7f49);
}

static long get(uint16_t tag, uint8_t *b) {
    uint8_t *p = b;
    switch (tag) {
    case 0x4f:
        memcpy(p, aid, 16);
        return 16;
    case 0x5e:
        memcpy(p, c.login, c.login_len);
        return c.login_len;
    case 0x5b:
        memcpy(p, c.name, c.name_len);
        return c.name_len;
    case 0x5f2d:
        memcpy(p, c.lang, c.lang_len);
        return c.lang_len;
    case 0x5f35:
        *p = c.sex;
        return 1;
    case 0x5f50:
        memcpy(p, c.url, c.url_len);
        return c.url_len;
    case 0x5f52:
        memcpy(p, hist, sizeof hist);
        return sizeof hist;
    case 0x65:
        p = tlv(p, 0x5b, c.name, c.name_len);
        p = tlv(p, 0x5f2d, c.lang, c.lang_len);
        p = tlv(p, 0x5f35, &c.sex, 1);
        return p - b;
    case 0x6e: {
        p = tlv(p, 0x4f, aid, 16);
        p = tlv(p, 0x5f52, hist, sizeof hist);
        uint8_t *d = p;
        p = tlv(p, 0xc0, extcaps, sizeof extcaps);
        p = tlv(p, 0xc1, attr_ed, sizeof attr_ed);
        p = tlv(p, 0xc2, attr_cv, sizeof attr_cv);
        p = tlv(p, 0xc3, attr_ed, sizeof attr_ed);
        *p++ = 0xc4, *p++ = 7;
        p = pw_status(p);
        p = tlv(p, 0xc5, c.fp, 60);
        p = tlv(p, 0xc6, c.cafp, 60);
        p = tlv(p, 0xcd, c.date, 12);
        *p++ = 0xde, *p++ = 6;
        p = keyinfo(p);
        p = tlv(p, 0xd6, uif, 2);
        p = wrap(d, p, 0x73);
        return p - b;
    }
    case 0x7a: {
        uint8_t n[3] = {c.counter >> 16, c.counter >> 8, c.counter};
        p = tlv(p, 0x93, n, 3);
        return p - b;
    }
    case 0x93:
        p[0] = c.counter >> 16, p[1] = c.counter >> 8, p[2] = c.counter;
        return 3;
    case 0xc0:
        memcpy(p, extcaps, sizeof extcaps);
        return sizeof extcaps;
    case 0xc1:
    case 0xc3:
        memcpy(p, attr_ed, sizeof attr_ed);
        return sizeof attr_ed;
    case 0xc2:
        memcpy(p, attr_cv, sizeof attr_cv);
        return sizeof attr_cv;
    case 0xc4:
        return pw_status(p) - b;
    case 0xc5:
        memcpy(p, c.fp, 60);
        return 60;
    case 0xc6:
        memcpy(p, c.cafp, 60);
        return 60;
    case 0xcd:
        memcpy(p, c.date, 12);
        return 12;
    case 0xd6:
        memcpy(p, uif, 2);
        return 2;
    case 0xde:
        return keyinfo(p) - b;
    case 0x7f21:
        return 0;
    }
    return -1;
}

static uint16_t put(uint16_t tag, const uint8_t *d, size_t n) {
    if (!ok3)
        return SW_SECURITY;
    switch (tag) {
    case 0x5b:
        if (n > sizeof c.name)
            return SW_DATA;
        memcpy(c.name, d, n), c.name_len = n;
        break;
    case 0x5f2d:
        if (n > sizeof c.lang)
            return SW_DATA;
        memcpy(c.lang, d, n), c.lang_len = n;
        break;
    case 0x5f35:
        if (n != 1)
            return SW_DATA;
        c.sex = d[0];
        break;
    case 0x5f50:
        if (n > sizeof c.url)
            return SW_DATA;
        memcpy(c.url, d, n), c.url_len = n;
        break;
    case 0x5e:
        if (n > sizeof c.login)
            return SW_DATA;
        memcpy(c.login, d, n), c.login_len = n;
        break;
    case 0xc4:
        if (n < 1 || d[0] > 1)
            return SW_DATA;
        c.multi = d[0];
        break;
    case 0xc7:
    case 0xc8:
    case 0xc9:
        if (n != 20)
            return SW_DATA;
        memcpy(c.fp[tag - 0xc7], d, 20);
        break;
    case 0xca:
    case 0xcb:
    case 0xcc:
        if (n != 20)
            return SW_DATA;
        memcpy(c.cafp[tag - 0xca], d, 20);
        break;
    case 0xce:
    case 0xcf:
    case 0xd0:
        if (n != 4)
            return SW_DATA;
        memcpy(c.date[tag - 0xce], d, 4);
        break;
    case 0xc1:
    case 0xc3:
        return (n == 10 || (n == 11 && d[10] == 0xff)) && !memcmp(d, attr_ed, 10) ? SW_OK : SW_DATA;
    case 0xc2:
        return (n == 11 || (n == 12 && d[11] == 0xff)) && !memcmp(d, attr_cv, 11) ? SW_OK : SW_DATA;
    case 0xd6:
        return n == 2 && !memcmp(d, uif, 2) ? SW_OK : SW_CONDITIONS;
    default:
        return SW_NO_REF;
    }
    save();
    return SW_OK;
}

static void reply(uint16_t sw) {
    size_t k = 0;
    if (sw == SW_OK) {
        size_t cap = res_le ? res_le : 256;
        k = res_len - res_off;
        if (k > cap)
            k = cap;
    }
    uint8_t *p = out + CCID_HDR;
    memcpy(p, res + res_off, k);
    res_off += k;
    if (sw == SW_OK && res_off < res_len) {
        size_t left = res_len - res_off;
        sw = 0x6100 | (left > 255 ? 0 : left);
    }
    p[k] = sw >> 8;
    p[k + 1] = sw;
    size_t n = k + 2;
    out[0] = 0x80;
    out[1] = n, out[2] = n >> 8, out[3] = 0, out[4] = 0;
    out[5] = 0, out[6] = seq, out[7] = 0, out[8] = 0, out[9] = 0;
    ccid_send(out, CCID_HDR + n, true);
}

static void result(uint8_t *end, uint16_t sw) {
    res_len = end - res;
    res_off = 0;
    reply(sw);
}

static void ask(uint8_t which, uint8_t kind, uint32_t hold) {
    op = which;
    box.id = ctap_prompt_id();
    box.kind = kind;
    box.hold = hold;
    box.result = 0;
    box.cancel = 0;
    __dmb();
    box.req = 1;
    te();
}

static void ui_done(uint16_t id, uint8_t r, void *u) {
    (void)u;
    if (box.id == id) {
        __dmb();
        box.result = r;
    }
}

void pgp_ui(void) {
    if (box.req) {
        __dmb();
        box.req = 0;
        bool ok = box.hold ? prompt_open_hold(box.id, box.kind, ASK_S, box.hold, ui_done, NULL)
                           : prompt_open(box.id, box.kind, ASK_S, ui_done, NULL);
        if (!ok)
            box.result = PR_BUSY;
    }
    if (box.cancel) {
        box.cancel = 0;
        prompt_cancel(box.id);
    }
}

static uint16_t do_sign(uint8_t **end) {
    uint8_t seed[32], sk[64], pk[32];
    if (!unseal(sk1, seed))
        return SW_UNKNOWN;
    bootsel_block();
    crypto_ed25519_key_pair(sk, pk, seed);
    crypto_ed25519_sign(res, sk, op_data, op_len);
    bootsel_unblock();
    cr_wipe(sk, sizeof sk);
    c.counter++;
    if (!c.multi)
        ok81 = false;
    save();
    *end = res + 64;
    return SW_OK;
}

static uint16_t do_gen(uint8_t **end) {
    uint8_t seed[32], keep[32], sk[64];
    cr_random(seed, 32);
    memcpy(keep, seed, 32);
    bootsel_block();
    crypto_ed25519_key_pair(sk, c.pub, seed);
    bootsel_unblock();
    cr_wipe(sk, sizeof sk);
    seal(keep);
    cr_wipe(keep, sizeof keep);
    c.key = 1;
    c.counter = 0;
    memset(c.fp[0], 0, 20);
    memset(c.date[0], 0, 4);
    save();
    *end = pubkey(res);
    return SW_OK;
}

static uint16_t do_unblock(void) {
    if (!set_pin1(op_data, op_len))
        return SW_MEMORY;
    drop_key();
    c.tries1 = TRIES;
    ok81 = ok82 = false;
    cr_wipe(sk1, sizeof sk1);
    save();
    return SW_OK;
}

static void finish(bool yes) {
    uint8_t *end = res;
    uint16_t sw = SW_CONDITIONS;
    uint8_t which = op;
    op = OP_NONE;
    if (yes) {
        if (which == OP_SIGN)
            sw = do_sign(&end);
        else if (which == OP_GEN)
            sw = do_gen(&end);
        else if (which == OP_UNBLOCK)
            sw = do_unblock();
        else if (which == OP_RESET) {
            factory();
            c.terminated = 1;
            save();
            sw = SW_OK;
        }
    }
    cr_wipe(op_data, sizeof op_data);
    result(end, sw);
}

static bool pin_len_ok(int ref, size_t n) { return n >= (ref == 3 ? 8u : 6u) && n <= 127; }

static void cmd(uint8_t ins, uint8_t p1, uint8_t p2, const uint8_t *d, size_t lc, size_t le) {
    if (ins != 0xc0)
        res_len = res_off = 0;
    res_le = le;
    if (c.terminated && ins != 0xa4 && ins != 0x44) {
        reply(SW_TERMINATED);
        return;
    }
    switch (ins) {
    case 0xa4:
        if (p1 != 4 || lc < 5 || lc > 16 || memcmp(d, aid, lc))
            reply(SW_NO_FILE);
        else
            reply(c.terminated ? SW_TERMINATED : SW_OK);
        return;
    case 0x44:
        if (c.terminated) {
            c.terminated = 0;
            save();
        }
        reply(SW_OK);
        return;
    case 0xc0:
        reply(SW_OK);
        return;
    case 0xca: {
        long n = get(p1 << 8 | p2, res);
        if (n < 0)
            reply(SW_NO_REF);
        else
            result(res + n, SW_OK);
        return;
    }
    case 0xda:
        reply(put(p1 << 8 | p2, d, lc));
        return;
    case 0x20: {
        if ((p1 != 0 && p1 != 0xff) || p2 < 0x81 || p2 > 0x83) {
            reply(SW_P1P2);
            return;
        }
        bool *f = p2 == 0x81 ? &ok81 : p2 == 0x82 ? &ok82 : &ok3;
        int ref = p2 == 0x83 ? 3 : 1;
        if (p1 == 0xff) {
            *f = false;
            if (!ok81 && !ok82)
                cr_wipe(sk1, sizeof sk1);
            reply(SW_OK);
            return;
        }
        if (!lc) {
            uint8_t t = ref == 3 ? c.tries3 : c.tries1;
            reply(*f ? SW_OK : t ? 0x63c0 | t : SW_BLOCKED);
            return;
        }
        if (!pin_len_ok(ref, lc)) {
            reply(SW_DATA);
            return;
        }
        uint8_t sk[32];
        uint16_t sw = check_pin(ref, d, lc, sk);
        if (sw == SW_OK) {
            *f = true;
            if (ref == 1 && !c.def1)
                memcpy(sk1, sk, 32);
        }
        cr_wipe(sk, sizeof sk);
        reply(sw);
        return;
    }
    case 0x24: {
        if (p1 || (p2 != 0x81 && p2 != 0x83)) {
            reply(SW_P1P2);
            return;
        }
        int ref = p2 == 0x83 ? 3 : 1;
        size_t old = ref == 3 ? c.len3 : c.len1;
        if (lc <= old || !pin_len_ok(ref, lc - old)) {
            reply(SW_DATA);
            return;
        }
        uint8_t sk[32], seed[32];
        uint16_t sw = check_pin(ref, d, old, sk);
        if (sw == SW_OK && ref == 1 && c.key && !unseal(sk, seed))
            sw = SW_UNKNOWN;
        if (sw == SW_OK) {
            if (ref == 1) {
                if (!set_pin1(d + old, lc - old))
                    sw = SW_MEMORY;
                else if (c.key)
                    seal(seed);
                ok81 = ok82 = false;
                cr_wipe(sk1, sizeof sk1);
            } else {
                uint8_t o[64];
                if (!kdf(d + old, lc - old, 3, o))
                    sw = SW_MEMORY;
                else {
                    memcpy(c.ver3, o, 32);
                    c.len3 = lc - old;
                    c.def3 = 0;
                }
                cr_wipe(o, sizeof o);
                ok3 = false;
            }
            if (sw == SW_OK)
                save();
        }
        cr_wipe(sk, sizeof sk);
        cr_wipe(seed, sizeof seed);
        reply(sw);
        return;
    }
    case 0x2c:
        if (p2 != 0x81 || (p1 != 0 && p1 != 2)) {
            reply(SW_P1P2);
            return;
        }
        if (p1 == 0 || !ok3) {
            reply(SW_SECURITY);
            return;
        }
        if (!pin_len_ok(1, lc)) {
            reply(SW_DATA);
            return;
        }
        memcpy(op_data, d, lc);
        op_len = lc;
        if (c.key) {
            ask(OP_UNBLOCK, PK_GPG, 0);
            return;
        }
        reply(do_unblock());
        cr_wipe(op_data, sizeof op_data);
        return;
    case 0x47:
        if ((p1 != 0x80 && p1 != 0x81) || p2) {
            reply(SW_P1P2);
            return;
        }
        if (lc < 1 || (d[0] != 0xb6 && d[0] != 0xb8 && d[0] != 0xa4)) {
            reply(SW_DATA);
            return;
        }
        if (d[0] != 0xb6) {
            reply(SW_NO_REF);
            return;
        }
        if (p1 == 0x81) {
            if (!c.key)
                reply(SW_NO_REF);
            else
                result(pubkey(res), SW_OK);
            return;
        }
        if (!ok3) {
            reply(SW_SECURITY);
            return;
        }
        if (c.def1 || c.def3) {
            reply(SW_CONDITIONS);
            return;
        }
        ask(OP_GEN, PK_GPG, 0);
        return;
    case 0x2a:
        if (p1 != 0x9e || p2 != 0x9a) {
            reply(p1 == 0x80 && p2 == 0x86 ? SW_NO_REF : SW_P1P2);
            return;
        }
        if (!c.key) {
            reply(SW_NO_REF);
            return;
        }
        if (c.def1 || c.def3) {
            reply(SW_CONDITIONS);
            return;
        }
        if (!ok81) {
            reply(SW_SECURITY);
            return;
        }
        if (!lc || lc > sizeof op_data) {
            reply(SW_DATA);
            return;
        }
        memcpy(op_data, d, lc);
        op_len = lc;
        ask(OP_SIGN, PK_GPG, 0);
        return;
    case 0x88:
        reply(SW_NO_REF);
        return;
    case 0x84:
        if (!le || le > 128) {
            reply(SW_LEN);
            return;
        }
        cr_random(res, le);
        result(res + le, SW_OK);
        return;
    case 0xe6:
        if (!ok3 && c.tries3) {
            reply(SW_SECURITY);
            return;
        }
        ask(OP_RESET, PK_RESET, 3000);
        return;
    }
    reply(SW_INS);
}

static void apdu(const uint8_t *a, size_t n) {
    if (n < 4) {
        reply(SW_LEN);
        return;
    }
    uint8_t cla = a[0], ins = a[1], p1 = a[2], p2 = a[3];
    size_t lc = 0, le = 0;
    const uint8_t *d = NULL;
    if (n == 5)
        le = a[4] ? a[4] : 256;
    else if (n > 5) {
        lc = a[4];
        if (!lc || n < 5 + lc || n > 6 + lc) {
            reply(SW_LEN);
            return;
        }
        d = a + 5;
        if (n == 6 + lc)
            le = a[5 + lc] ? a[5 + lc] : 256;
    }
    if (cla & ~0x10) {
        reply(SW_CLA);
        return;
    }
    if (cla & 0x10 || chain_len) {
        if (chain_len + lc > sizeof chain) {
            chain_len = 0;
            reply(SW_LEN);
            return;
        }
        memcpy(chain + chain_len, d, lc);
        chain_len += lc;
        if (cla & 0x10) {
            res_len = res_off = 0;
            reply(SW_OK);
            return;
        }
        lc = chain_len;
        d = chain;
        chain_len = 0;
    }
    cmd(ins, p1, p2, d, lc, le);
}

static void slot_reply(uint8_t type, const uint8_t *d, size_t n, uint8_t status, uint8_t err, uint8_t spec) {
    out[0] = type;
    out[1] = n, out[2] = n >> 8, out[3] = 0, out[4] = 0;
    out[5] = 0, out[6] = seq;
    out[7] = status | (powered ? 0 : 1);
    out[8] = err;
    out[9] = spec;
    memcpy(out + CCID_HDR, d, n);
    ccid_send(out, CCID_HDR + n, true);
}

void pgp_tick(void) {
    if (op) {
        if (box.result)
            finish(box.result == PR_APPROVE);
        else if (time_us_64() - te_at > TE_US)
            te();
        return;
    }
    size_t n;
    const uint8_t *m = ccid_poll(&n);
    if (!m)
        return;
    memcpy(msg, m, n);
    seq = msg[6];
    static const uint8_t t1[7] = {0x11, 0x10, 0x00, 0x55, 0x03, 0xfe, 0x00};
    if (msg[5]) {
        slot_reply(0x81, NULL, 0, 0x40, 5, 0);
        return;
    }
    switch (msg[0]) {
    case 0x62:
        powered = true;
        chain_len = 0;
        slot_reply(0x80, atr, sizeof atr, 0, 0, 0);
        return;
    case 0x63:
        powered = false;
        slot_reply(0x81, NULL, 0, 0, 0, 0);
        return;
    case 0x65:
        slot_reply(0x81, NULL, 0, 0, 0, 0);
        return;
    case 0x6f:
        if (!powered) {
            slot_reply(0x80, NULL, 0, 0x40, 0xfe, 0);
            return;
        }
        apdu(msg + CCID_HDR, n - CCID_HDR);
        return;
    case 0x61:
    case 0x6c:
    case 0x6d:
        slot_reply(0x82, t1, sizeof t1, 0, 0, 1);
        return;
    }
    slot_reply(0x81, NULL, 0, 0x40, 0, 0);
}

void pgp_init(void) {
    uint8_t id[PICO_UNIQUE_BOARD_ID_SIZE_BYTES];
    pico_get_unique_board_id((pico_unique_board_id_t *)id);
    static const uint8_t head[10] = {0xd2, 0x76, 0x00, 0x01, 0x24, 0x01, 0x03, 0x04, 0xff, 0x00};
    memcpy(aid, head, 10);
    memcpy(aid + 10, id + PICO_UNIQUE_BOARD_ID_SIZE_BYTES - 4, 4);
    static const uint8_t atr_head[10] = {0x3b, 0xda, 0x11, 0xff, 0x81, 0xb1, 0xfe, 0x55, 0x1f, 0x03};
    memcpy(atr, atr_head, 10);
    memcpy(atr + 10, hist, 10);
    for (int i = 1; i < 20; i++)
        atr[20] ^= atr[i];
    const card_t *a = at(0), *b = at(1);
    bool va = valid(a), vb = valid(b);
    if (va && (!vb || (int32_t)(a->seq - b->seq) > 0))
        memcpy(&c, a, sizeof c), cur = 0;
    else if (vb)
        memcpy(&c, b, sizeof c), cur = 1;
    else {
        cur = 1;
        factory();
        save();
    }
}
