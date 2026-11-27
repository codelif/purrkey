#include "ctap.h"

#include <string.h>

#include "bootsel.h"
#include "cat.h"
#include "cbor.h"
#include "crypto.h"
#include "hardware/sync.h"
#include "hid.h"
#include "pico/multicore.h"
#include "pico/time.h"
#include "prompt.h"
#include "proto.h"
#include "mgmt.h"
#include "pgp.h"
#include "store.h"
#include "totp.h"

enum { C_MAKE = 1, C_GET = 2, C_INFO = 4, C_PIN = 6, C_RESET = 7, C_NEXT = 8, C_SELECT = 0x0b, C_BLOBS = 0x0c };
enum {
    S_OK = 0,
    S_INVALID_CMD = 0x01,
    S_INVALID_PAR = 0x02,
    S_INVALID_LEN = 0x03,
    S_INVALID_SEQ = 0x04,
    S_CBOR_TYPE = 0x11,
    S_INVALID_CBOR = 0x12,
    S_MISSING = 0x14,
    S_EXCLUDED = 0x19,
    S_UNSUPPORTED_ALG = 0x26,
    S_DENIED = 0x27,
    S_STORE_FULL = 0x28,
    S_UNSUPPORTED_OPT = 0x2b,
    S_INVALID_OPT = 0x2c,
    S_KA_CANCEL = 0x2d,
    S_NO_CREDS = 0x2e,
    S_UA_TIMEOUT = 0x2f,
    S_NOT_ALLOWED = 0x30,
    S_PIN_AUTH_INVALID = 0x33,
    S_PIN_NOT_SET = 0x35,
    S_INTEGRITY = 0x3c,
    S_INVALID_SUB = 0x3e,
    S_BLOB_FULL = 0x3f,
    S_OTHER = 0x7f,
};

#define MAX_FRAG (HID_MAX_MSG - 64)
#define ASK_CAP_US 120000000ull

typedef struct {
    volatile uint16_t id;
    volatile uint8_t kind, req, cancel, result;
    volatile uint32_t hold;
} box_t;

static box_t box[2];
static volatile bool wink;

static void ui_done(uint16_t id, uint8_t r, void *u) {
    box_t *b = u;
    if (b->id == id) {
        __dmb();
        b->result = r;
    }
}

void ctap_ui(void) {
    for (int i = 0; i < 2; i++) {
        box_t *b = &box[i];
        if (b->req) {
            __dmb();
            b->req = 0;
            if (b->hold)
                prompt_open_hold(b->id, b->kind, 0, b->hold, ui_done, b);
            else
                prompt_open(b->id, b->kind, 0, ui_done, b);
        }
        if (b->cancel) {
            b->cancel = 0;
            prompt_cancel(b->id);
        }
    }
    if (wink) {
        wink = false;
        anim_double();
    }
}

static uint16_t next_id;

uint16_t ctap_prompt_id(void) { return 0x8000 | (++next_id & 0x7fff); }

static void ui_start(box_t *b, uint8_t kind, uint32_t hold) {
    b->id = ctap_prompt_id();
    b->kind = kind;
    b->hold = hold;
    b->result = 0;
    b->cancel = 0;
    __dmb();
    b->req = 1;
}

void ctap_ask_start(uint8_t kind) { ui_start(&box[1], kind, 0); }

uint8_t ctap_ask_result(void) { return box[1].result; }

void ctap_ask_cancel(void) {
    if (box[1].id && !box[1].result)
        box[1].cancel = 1;
}

void ctap_ask_abort(void) {
    if (box[0].id && !box[0].result)
        box[0].cancel = 1;
}

uint8_t ctap_ask(uint8_t kind, uint32_t hold, bool hid) {
    box_t *b = &box[0];
    ui_start(b, kind, hold);
    bootsel_unblock();
    if (hid)
        hid_status(KA_UPNEEDED);
    uint64_t t0 = time_us_64();
    while (!b->result) {
        if (hid)
            hid_poll();
        bool c = hid && hid_cancelled();
        if (c || time_us_64() - t0 > ASK_CAP_US) {
            b->cancel = 1;
            while (!b->result)
                busy_wait_us(500);
            b->result = c ? PR_CANCEL : PR_TIMEOUT;
            break;
        }
        pgp_tick();
        busy_wait_us(1000);
    }
    if (hid)
        hid_status(KA_PROCESSING);
    bootsel_block();
    return b->result;
}

static uint8_t ask(uint8_t kind, uint32_t hold) { return ctap_ask(kind, hold, true); }

static uint8_t up_status(uint8_t r) {
    return r == PR_APPROVE ? S_OK : r == PR_CANCEL ? S_KA_CANCEL : r == PR_TIMEOUT ? S_UA_TIMEOUT : S_DENIED;
}

static uint8_t out[HID_MAX_MSG];
static uint8_t ka_priv[32], ka_pub[64];

static void reply(uint8_t status, size_t n) {
    out[0] = status;
    hid_reply(HID_CBOR, out, status ? 1 : n + 1);
}

static void sub_key(const char *label, const void *d, size_t n, uint8_t out32[32]) {
    cr_hmac2(store_master(), 32, label, strlen(label), d, n, out32);
}

static void make_id(uint8_t id[CRED_ID_LEN], const uint8_t rp_hash[32], uint8_t prot) {
    uint8_t k[32], m[32];
    id[0] = 1;
    cr_random(id + 1, 16);
    id[17] = prot;
    sub_key("purrkey mac", NULL, 0, k);
    cr_hmac2(k, 32, id, 18, rp_hash, 32, m);
    memcpy(id + 18, m, 16);
    cr_wipe(k, 32);
}

static bool check_id(const uint8_t *id, size_t n, const uint8_t rp_hash[32]) {
    if (n != CRED_ID_LEN || id[0] != 1)
        return false;
    uint8_t k[32], m[32];
    sub_key("purrkey mac", NULL, 0, k);
    cr_hmac2(k, 32, id, 18, rp_hash, 32, m);
    cr_wipe(k, 32);
    return cr_eq(m, id + 18, 16);
}

static bool cred_key(const uint8_t *id, const uint8_t rp_hash[32], uint8_t priv[32], uint8_t pub[64]) {
    uint8_t buf[48], seed[32];
    memcpy(buf, id + 1, 16);
    memcpy(buf + 16, rp_hash, 32);
    sub_key("purrkey key", buf, sizeof buf, seed);
    bool ok = cr_p256_from_seed(seed, priv, pub);
    cr_wipe(seed, 32);
    return ok;
}

static void cose_pub(cw_t *w, const uint8_t pub[64], int alg) {
    cw_map(w, 5);
    cw_int(w, 1);
    cw_int(w, 2);
    cw_int(w, 3);
    cw_int(w, alg);
    cw_int(w, -1);
    cw_int(w, 1);
    cw_int(w, -2);
    cw_bytes(w, pub, 32);
    cw_int(w, -3);
    cw_bytes(w, pub + 32, 32);
}

typedef struct {
    const uint8_t *p, *end;
} span_t;

static uint8_t params(const uint8_t *d, size_t n, span_t sp[16]) {
    memset(sp, 0, 16 * sizeof *sp);
    cr_t r = {d, d + n};
    size_t cnt;
    if (!cr_map(&r, &cnt))
        return S_INVALID_CBOR;
    for (size_t i = 0; i < cnt; i++) {
        int64_t k;
        if (cr_major(&r) > 1)
            return S_INVALID_CBOR;
        if (!cr_int(&r, &k))
            return S_INVALID_CBOR;
        const uint8_t *st = r.p;
        if (!cr_skip(&r))
            return S_INVALID_CBOR;
        if (k >= 1 && k < 16)
            sp[k] = (span_t){st, r.p};
    }
    return S_OK;
}

static cr_t rd(span_t s) { return (cr_t){s.p, s.end}; }

typedef struct {
    bool rk, up, uv, has_up, has_uv, has_rk;
} opts_t;

static uint8_t options(span_t s, opts_t *o) {
    if (!s.p)
        return S_OK;
    cr_t r = rd(s);
    size_t n;
    if (!cr_map(&r, &n))
        return S_CBOR_TYPE;
    for (size_t i = 0; i < n; i++) {
        const char *k;
        size_t kn;
        bool v;
        if (!cr_text(&r, &k, &kn))
            return S_CBOR_TYPE;
        if (cr_major(&r) != 7) {
            if (!cr_skip(&r))
                return S_INVALID_CBOR;
            continue;
        }
        if (!cr_bool(&r, &v))
            return S_CBOR_TYPE;
        if (cr_texteq(k, kn, "rk"))
            o->rk = v, o->has_rk = true;
        else if (cr_texteq(k, kn, "up"))
            o->up = v, o->has_up = true;
        else if (cr_texteq(k, kn, "uv"))
            o->uv = v, o->has_uv = true;
    }
    return S_OK;
}

static uint8_t zero_pin(span_t s) {
    cr_t r = rd(s);
    const uint8_t *p;
    size_t n;
    if (!cr_bytes(&r, &p, &n))
        return S_CBOR_TYPE;
    if (n)
        return S_PIN_AUTH_INVALID;
    uint8_t st = up_status(ask(PK_PASSKEY, 0));
    return st ? st : S_PIN_NOT_SET;
}

typedef struct {
    bool on;
    uint8_t proto, peer[64], salt_enc[80], salt_auth[32];
    size_t enc_n, auth_n;
} hmac_req_t;

static uint8_t hmac_parse(cr_t *r, hmac_req_t *h) {
    size_t n;
    if (!cr_map(r, &n))
        return S_CBOR_TYPE;
    h->proto = 1;
    bool kx = false, ky = false;
    for (size_t i = 0; i < n; i++) {
        int64_t k;
        if (!cr_int(r, &k))
            return S_CBOR_TYPE;
        const uint8_t *p;
        size_t pn;
        if (k == 1) {
            size_t m;
            if (!cr_map(r, &m))
                return S_CBOR_TYPE;
            for (size_t j = 0; j < m; j++) {
                int64_t ck;
                if (!cr_int(r, &ck))
                    return S_CBOR_TYPE;
                if ((ck == -2 || ck == -3) && cr_major(r) == 2) {
                    if (!cr_bytes(r, &p, &pn) || pn != 32)
                        return S_INVALID_PAR;
                    memcpy(h->peer + (ck == -3 ? 32 : 0), p, 32);
                    *(ck == -2 ? &kx : &ky) = true;
                } else if (!cr_skip(r)) {
                    return S_INVALID_CBOR;
                }
            }
        } else if (k == 2 || k == 3) {
            if (!cr_bytes(r, &p, &pn) || pn > (k == 2 ? 80u : 32u))
                return S_INVALID_PAR;
            memcpy(k == 2 ? h->salt_enc : h->salt_auth, p, pn);
            *(k == 2 ? &h->enc_n : &h->auth_n) = pn;
        } else if (k == 4) {
            int64_t v;
            if (!cr_int(r, &v) || (v != 1 && v != 2))
                return S_INVALID_PAR;
            h->proto = v;
        } else if (!cr_skip(r)) {
            return S_INVALID_CBOR;
        }
    }
    if (!kx || !ky || !h->enc_n || !h->auth_n)
        return S_MISSING;
    h->on = true;
    return S_OK;
}

static uint8_t hmac_eval(const hmac_req_t *h, const uint8_t *cred_id, uint8_t *res, size_t *res_n) {
    uint8_t z[32], hk[32], ak[32], mac[32], salts[64], outs[64], cr[32];
    if (!cr_p256_ecdh(ka_priv, h->peer, z))
        return S_INVALID_PAR;
    const uint8_t *ct = h->salt_enc;
    size_t ctn = h->enc_n;
    uint8_t iv[16] = {0};
    if (h->proto == 1) {
        cr_sha256(z, 32, hk);
        memcpy(ak, hk, 32);
    } else {
        cr_hkdf(z, 32, "CTAP2 HMAC key", hk);
        cr_hkdf(z, 32, "CTAP2 AES key", ak);
        if (ctn < 16)
            return S_INVALID_LEN;
        memcpy(iv, ct, 16);
        ct += 16, ctn -= 16;
    }
    cr_wipe(z, 32);
    cr_hmac(hk, 32, h->salt_enc, h->enc_n, mac);
    size_t want = h->proto == 1 ? 16 : 32;
    uint8_t st = S_OK;
    if (h->auth_n != want || !cr_eq(mac, h->salt_auth, want))
        st = S_PIN_AUTH_INVALID;
    else if ((ctn != 32 && ctn != 64) || !cr_aes_cbc(false, ak, iv, ct, ctn, salts))
        st = S_INVALID_LEN;
    if (!st) {
        sub_key("purrkey hmac", cred_id, CRED_ID_LEN, cr);
        cr_hmac(cr, 32, salts, 32, outs);
        if (ctn == 64)
            cr_hmac(cr, 32, salts + 32, 32, outs + 32);
        size_t off = 0;
        if (h->proto == 2) {
            cr_random(iv, 16);
            memcpy(res, iv, 16);
            off = 16;
        } else {
            memset(iv, 0, 16);
        }
        cr_aes_cbc(true, ak, iv, outs, ctn, res + off);
        *res_n = off + ctn;
    }
    cr_wipe(hk, 32), cr_wipe(ak, 32), cr_wipe(salts, 64), cr_wipe(outs, 64), cr_wipe(cr, 32);
    return st;
}

static void make_cred(const uint8_t *d, size_t n) {
    span_t sp[16];
    uint8_t st = params(d, n, sp);
    if (st)
        return reply(st, 0);
    if (!sp[1].p || !sp[2].p || !sp[3].p || !sp[4].p)
        return reply(S_MISSING, 0);
    cr_t r = rd(sp[1]);
    const uint8_t *cdh, *p;
    size_t cn, pn;
    if (!cr_bytes(&r, &cdh, &cn) || cn != 32)
        return reply(S_INVALID_PAR, 0);

    const char *rp_id = NULL;
    size_t rp_n = 0;
    r = rd(sp[2]);
    size_t m;
    if (!cr_map(&r, &m))
        return reply(S_CBOR_TYPE, 0);
    for (size_t i = 0; i < m; i++) {
        const char *k;
        size_t kn;
        if (!cr_text(&r, &k, &kn))
            return reply(S_CBOR_TYPE, 0);
        if (cr_texteq(k, kn, "id")) {
            if (!cr_text(&r, &rp_id, &rp_n))
                return reply(S_CBOR_TYPE, 0);
        } else if (!cr_skip(&r)) {
            return reply(S_INVALID_CBOR, 0);
        }
    }
    if (!rp_id)
        return reply(S_MISSING, 0);

    slot_t s;
    memset(&s, 0, sizeof s);
    bool has_uid = false;
    r = rd(sp[3]);
    if (!cr_map(&r, &m))
        return reply(S_CBOR_TYPE, 0);
    for (size_t i = 0; i < m; i++) {
        const char *k, *t;
        size_t kn, tn;
        if (!cr_text(&r, &k, &kn))
            return reply(S_CBOR_TYPE, 0);
        if (cr_texteq(k, kn, "id")) {
            if (!cr_bytes(&r, &p, &pn) || pn > 64)
                return reply(S_INVALID_PAR, 0);
            memcpy(s.uid, p, pn);
            s.uid_len = pn;
            has_uid = true;
        } else if (cr_texteq(k, kn, "name") || cr_texteq(k, kn, "displayName")) {
            bool nm = kn == 4;
            if (!cr_text(&r, &t, &tn))
                return reply(S_CBOR_TYPE, 0);
            tn = tn > 63 ? 63 : tn;
            memcpy(nm ? s.name : s.disp, t, tn);
            *(nm ? &s.name_len : &s.disp_len) = tn;
        } else if (!cr_skip(&r)) {
            return reply(S_INVALID_CBOR, 0);
        }
    }
    if (!has_uid)
        return reply(S_MISSING, 0);

    bool alg_ok = false;
    r = rd(sp[4]);
    if (!cr_array(&r, &m))
        return reply(S_CBOR_TYPE, 0);
    for (size_t i = 0; i < m; i++) {
        size_t mm;
        int64_t alg = 0;
        bool pk = false, has_alg = false, has_type = false;
        if (!cr_map(&r, &mm))
            return reply(S_CBOR_TYPE, 0);
        for (size_t j = 0; j < mm; j++) {
            const char *k, *t;
            size_t kn, tn;
            if (!cr_text(&r, &k, &kn))
                return reply(S_CBOR_TYPE, 0);
            if (cr_texteq(k, kn, "alg")) {
                if (!cr_int(&r, &alg))
                    return reply(S_CBOR_TYPE, 0);
                has_alg = true;
            } else if (cr_texteq(k, kn, "type")) {
                if (!cr_text(&r, &t, &tn))
                    return reply(S_CBOR_TYPE, 0);
                pk = cr_texteq(t, tn, "public-key");
                has_type = true;
            } else if (!cr_skip(&r)) {
                return reply(S_INVALID_CBOR, 0);
            }
        }
        if (!has_alg || !has_type)
            return reply(S_MISSING, 0);
        if (pk && alg == -7)
            alg_ok = true;
    }
    if (!alg_ok)
        return reply(S_UNSUPPORTED_ALG, 0);

    opts_t o = {0};
    if ((st = options(sp[7], &o)))
        return reply(st, 0);
    if (sp[8].p)
        return reply(zero_pin(sp[8]), 0);
    if (o.has_up && !o.up)
        return reply(S_INVALID_OPT, 0);

    uint8_t prot = 0;
    bool want_hmac = false, want_blob = false;
    if (sp[6].p) {
        r = rd(sp[6]);
        if (!cr_map(&r, &m))
            return reply(S_CBOR_TYPE, 0);
        for (size_t i = 0; i < m; i++) {
            const char *k;
            size_t kn;
            if (!cr_text(&r, &k, &kn))
                return reply(S_CBOR_TYPE, 0);
            if (cr_texteq(k, kn, "credProtect")) {
                int64_t v;
                if (!cr_int(&r, &v) || v < 1 || v > 3)
                    return reply(S_INVALID_PAR, 0);
                prot = v;
            } else if (cr_texteq(k, kn, "hmac-secret")) {
                if (!cr_bool(&r, &want_hmac))
                    return reply(S_CBOR_TYPE, 0);
            } else if (cr_texteq(k, kn, "largeBlobKey")) {
                if (!cr_bool(&r, &want_blob))
                    return reply(S_CBOR_TYPE, 0);
                if (!want_blob)
                    return reply(S_INVALID_OPT, 0);
            } else if (!cr_skip(&r)) {
                return reply(S_INVALID_CBOR, 0);
            }
        }
    }
    if (want_blob && !o.rk)
        return reply(S_INVALID_OPT, 0);

    uint8_t rp_hash[32];
    cr_sha256(rp_id, rp_n, rp_hash);

    if (sp[5].p) {
        r = rd(sp[5]);
        if (!cr_array(&r, &m))
            return reply(S_CBOR_TYPE, 0);
        bool hit = false;
        for (size_t i = 0; i < m; i++) {
            size_t mm;
            if (!cr_map(&r, &mm))
                return reply(S_CBOR_TYPE, 0);
            for (size_t j = 0; j < mm; j++) {
                const char *k;
                size_t kn;
                if (!cr_text(&r, &k, &kn))
                    return reply(S_CBOR_TYPE, 0);
                if (cr_texteq(k, kn, "id")) {
                    if (!cr_bytes(&r, &p, &pn))
                        return reply(S_CBOR_TYPE, 0);
                    hit |= check_id(p, pn, rp_hash);
                } else if (!cr_skip(&r)) {
                    return reply(S_INVALID_CBOR, 0);
                }
            }
        }
        if (hit) {
            st = up_status(ask(PK_PASSKEY, 0));
            return reply(st ? st : S_EXCLUDED, 0);
        }
    }

    int slot = -1;
    if (o.rk) {
        slot = store_find(rp_hash, s.uid, s.uid_len);
        if (slot < 0)
            slot = store_free_slot();
        if (slot < 0)
            return reply(S_STORE_FULL, 0);
    }

    if ((st = up_status(ask(PK_PASSKEY, 0))))
        return reply(st, 0);

    uint8_t id[CRED_ID_LEN], priv[32], pub[64];
    make_id(id, rp_hash, prot);
    if (!cred_key(id, rp_hash, priv, pub))
        return reply(S_OTHER, 0);
    cr_wipe(priv, 32);

    if (o.rk) {
        memcpy(s.id, id, CRED_ID_LEN);
        memcpy(s.rp_hash, rp_hash, 32);
        s.prot = prot;
        s.rp_len = rp_n > 64 ? 64 : rp_n;
        memcpy(s.rp, rp_id, s.rp_len);
        if (!store_put(slot, &s))
            return reply(S_OTHER, 0);
    }

    cw_t w = {out + 1, 0, sizeof out - 1};
    cw_map(&w, want_blob ? 4 : 3);
    cw_int(&w, 1);
    cw_text(&w, "none");
    cw_int(&w, 2);
    uint8_t ad[400];
    cw_t a = {ad, 0, sizeof ad};
    cw_raw(&a, rp_hash, 32);
    uint8_t fl = 0x41 | (o.uv ? 0x04 : 0) | (prot || want_hmac ? 0x80 : 0);
    static const uint8_t zero[20];
    cw_raw(&a, &fl, 1);
    cw_raw(&a, zero, 4);
    cw_raw(&a, zero, 16);
    uint8_t L[2] = {0, CRED_ID_LEN};
    cw_raw(&a, L, 2);
    cw_raw(&a, id, CRED_ID_LEN);
    cose_pub(&a, pub, -7);
    if (prot || want_hmac) {
        cw_map(&a, (prot > 0) + want_hmac);
        if (prot) {
            cw_text(&a, "credProtect");
            cw_int(&a, prot);
        }
        if (want_hmac) {
            cw_text(&a, "hmac-secret");
            cw_bool(&a, true);
        }
    }
    cw_bytes(&w, ad, a.n);
    cw_int(&w, 3);
    cw_map(&w, 0);
    if (want_blob) {
        uint8_t bk[32];
        sub_key("purrkey blob", id, CRED_ID_LEN, bk);
        cw_int(&w, 5);
        cw_bytes(&w, bk, 32);
    }
    reply(w.err ? S_OTHER : S_OK, w.n);
}

static struct {
    int list[STORE_SLOTS];
    int n, pos;
    uint8_t rp_hash[32], cdh[32], flags;
    bool want_blob;
    hmac_req_t h;
    uint64_t at;
} ga;

static void assertion(const uint8_t *id, const slot_t *s, bool first) {
    uint8_t priv[32], ad[128], sig[80], hres[96];
    size_t hn = 0;
    uint8_t fl = ga.flags;
    if (ga.h.on) {
        uint8_t st = hmac_eval(&ga.h, id, hres, &hn);
        if (st)
            return reply(st, 0);
        fl |= 0x80;
    }
    if (!cred_key(id, ga.rp_hash, priv, NULL))
        return reply(S_OTHER, 0);
    cw_t a = {ad, 0, sizeof ad};
    static const uint8_t zero[4];
    cw_raw(&a, ga.rp_hash, 32);
    cw_raw(&a, &fl, 1);
    cw_raw(&a, zero, 4);
    if (ga.h.on) {
        cw_map(&a, 1);
        cw_text(&a, "hmac-secret");
        cw_bytes(&a, hres, hn);
    }
    uint8_t hash[32];
    {
        uint8_t m[128 + 32];
        memcpy(m, ad, a.n);
        memcpy(m + a.n, ga.cdh, 32);
        cr_sha256(m, a.n + 32, hash);
    }
    size_t sn = cr_p256_sign(priv, hash, sig, sizeof sig);
    cr_wipe(priv, 32);
    if (!sn)
        return reply(S_OTHER, 0);

    bool multi = first && ga.n > 1;
    cw_t w = {out + 1, 0, sizeof out - 1};
    cw_map(&w, 3 + (s != NULL) + multi + ga.want_blob);
    cw_int(&w, 1);
    cw_map(&w, 2);
    cw_text(&w, "id");
    cw_bytes(&w, id, CRED_ID_LEN);
    cw_text(&w, "type");
    cw_text(&w, "public-key");
    cw_int(&w, 2);
    cw_bytes(&w, ad, a.n);
    cw_int(&w, 3);
    cw_bytes(&w, sig, sn);
    if (s) {
        bool names = ga.n > 1;
        cw_int(&w, 4);
        cw_map(&w, 1 + (names && s->name_len) + (names && s->disp_len));
        cw_text(&w, "id");
        cw_bytes(&w, s->uid, s->uid_len);
        if (names && s->name_len) {
            cw_text(&w, "name");
            cw_head(&w, 3, s->name_len);
            cw_raw(&w, s->name, s->name_len);
        }
        if (names && s->disp_len) {
            cw_text(&w, "displayName");
            cw_head(&w, 3, s->disp_len);
            cw_raw(&w, s->disp, s->disp_len);
        }
    }
    if (multi) {
        cw_int(&w, 5);
        cw_int(&w, ga.n);
    }
    if (ga.want_blob) {
        uint8_t bk[32];
        sub_key("purrkey blob", id, CRED_ID_LEN, bk);
        cw_int(&w, 7);
        cw_bytes(&w, bk, 32);
    }
    reply(w.err ? S_OTHER : S_OK, w.n);
}

static void get_assert(const uint8_t *d, size_t n) {
    span_t sp[16];
    uint8_t st = params(d, n, sp);
    ga.n = 0;
    if (st)
        return reply(st, 0);
    if (!sp[1].p || !sp[2].p)
        return reply(S_MISSING, 0);
    cr_t r = rd(sp[1]);
    const char *rp_id;
    const uint8_t *cdh, *p;
    size_t rn, cn, pn, m;
    if (!cr_text(&r, &rp_id, &rn))
        return reply(S_CBOR_TYPE, 0);
    r = rd(sp[2]);
    if (!cr_bytes(&r, &cdh, &cn) || cn != 32)
        return reply(S_INVALID_PAR, 0);
    opts_t o = {.up = true};
    if ((st = options(sp[5], &o)))
        return reply(st, 0);
    if (sp[6].p)
        return reply(zero_pin(sp[6]), 0);
    if (o.has_rk)
        return reply(S_UNSUPPORTED_OPT, 0);

    memset(&ga.h, 0, sizeof ga.h);
    ga.want_blob = false;
    if (sp[4].p) {
        r = rd(sp[4]);
        if (!cr_map(&r, &m))
            return reply(S_CBOR_TYPE, 0);
        for (size_t i = 0; i < m; i++) {
            const char *k;
            size_t kn;
            if (!cr_text(&r, &k, &kn))
                return reply(S_CBOR_TYPE, 0);
            if (cr_texteq(k, kn, "hmac-secret")) {
                if ((st = hmac_parse(&r, &ga.h)))
                    return reply(st, 0);
            } else if (cr_texteq(k, kn, "largeBlobKey")) {
                bool v;
                if (!cr_bool(&r, &v))
                    return reply(S_CBOR_TYPE, 0);
                if (!v)
                    return reply(S_INVALID_OPT, 0);
                ga.want_blob = true;
            } else if (!cr_skip(&r)) {
                return reply(S_INVALID_CBOR, 0);
            }
        }
    }

    cr_sha256(rp_id, rn, ga.rp_hash);
    memcpy(ga.cdh, cdh, 32);
    static uint8_t allow_id[CRED_ID_LEN];
    bool allowed = false;
    if (sp[3].p) {
        r = rd(sp[3]);
        if (!cr_array(&r, &m))
            return reply(S_CBOR_TYPE, 0);
        for (size_t i = 0; i < m; i++) {
            size_t mm;
            if (!cr_map(&r, &mm))
                return reply(S_CBOR_TYPE, 0);
            for (size_t j = 0; j < mm; j++) {
                const char *k;
                size_t kn;
                if (!cr_text(&r, &k, &kn))
                    return reply(S_CBOR_TYPE, 0);
                if (cr_texteq(k, kn, "id")) {
                    if (!cr_bytes(&r, &p, &pn))
                        return reply(S_CBOR_TYPE, 0);
                    if (!allowed && check_id(p, pn, ga.rp_hash) && ((p[17] & 3) < 3 || o.uv)) {
                        memcpy(allow_id, p, CRED_ID_LEN);
                        allowed = true;
                    }
                } else if (!cr_skip(&r)) {
                    return reply(S_INVALID_CBOR, 0);
                }
            }
        }
        if (!allowed)
            return reply(S_NO_CREDS, 0);
    } else {
        for (int i = 0; i < STORE_SLOTS; i++) {
            const slot_t *s = store_slot(i);
            if (s && !memcmp(s->rp_hash, ga.rp_hash, 32) && (s->prot < 2 || o.uv)) {
                int k = ga.n++;
                while (k > 0 && store_slot(ga.list[k - 1])->seq < s->seq) {
                    ga.list[k] = ga.list[k - 1];
                    k--;
                }
                ga.list[k] = i;
            }
        }
        if (!ga.n)
            return reply(S_NO_CREDS, 0);
    }

    ga.flags = 0;
    if (o.up || o.uv) {
        if ((st = up_status(ask(PK_PASSKEY, 0)))) {
            ga.n = 0;
            return reply(st, 0);
        }
        ga.flags = 1 | (o.uv ? 0x04 : 0);
    }
    ga.pos = 1;
    ga.at = time_us_64();
    if (allowed) {
        const slot_t *s = NULL;
        for (int i = 0; i < STORE_SLOTS && !s; i++) {
            const slot_t *c = store_slot(i);
            if (c && !memcmp(c->id, allow_id, CRED_ID_LEN))
                s = c;
        }
        ga.n = 0;
        return assertion(allow_id, s, true);
    }
    const slot_t *s = store_slot(ga.list[0]);
    assertion(s->id, s, true);
}

static void get_next(void) {
    if (!ga.n || ga.pos >= ga.n || time_us_64() - ga.at > 30000000)
        return reply(S_NOT_ALLOWED, 0);
    const slot_t *s = store_slot(ga.list[ga.pos++]);
    ga.at = time_us_64();
    if (!s)
        return reply(S_NO_CREDS, 0);
    assertion(s->id, s, false);
}

static void client_pin(const uint8_t *d, size_t n) {
    span_t sp[16];
    uint8_t st = params(d, n, sp);
    if (st)
        return reply(st, 0);
    if (!sp[2].p)
        return reply(S_MISSING, 0);
    cr_t r = rd(sp[2]);
    int64_t sub;
    if (!cr_int(&r, &sub))
        return reply(S_CBOR_TYPE, 0);
    if (sub != 2)
        return reply(S_INVALID_SUB, 0);
    cw_t w = {out + 1, 0, sizeof out - 1};
    cw_map(&w, 1);
    cw_int(&w, 1);
    cose_pub(&w, ka_pub, -25);
    reply(S_OK, w.n);
}

static void new_ka(void) { cr_p256_new(ka_priv, ka_pub); }

static void reset(void) {
    if (time_us_64() > 10000000)
        return reply(S_NOT_ALLOWED, 0);
    uint8_t st = up_status(ask(PK_RESET, 3000));
    if (st)
        return reply(st, 0);
    store_wipe();
    new_ka();
    ga.n = 0;
    reply(S_OK, 0);
}

static uint8_t blob_buf[BLOB_MAX];
static size_t blob_want, blob_next;

static size_t blob_get(const uint8_t **p) {
    static uint8_t empty[17] = {0x80};
    size_t n = store_blob(p);
    if (n >= 17)
        return n;
    uint8_t h[32];
    cr_sha256(empty, 1, h);
    memcpy(empty + 1, h, 16);
    *p = empty;
    return 17;
}

static void blobs(const uint8_t *d, size_t n) {
    span_t sp[16];
    uint8_t st = params(d, n, sp);
    if (st)
        return reply(st, 0);
    if (!sp[3].p || (!sp[1].p == !sp[2].p))
        return reply(sp[3].p ? S_INVALID_PAR : S_MISSING, 0);
    int64_t off, len = -1, get;
    cr_t r = rd(sp[3]);
    if (!cr_int(&r, &off) || off < 0)
        return reply(S_CBOR_TYPE, 0);
    if (sp[4].p) {
        r = rd(sp[4]);
        if (!cr_int(&r, &len) || len < 0)
            return reply(S_CBOR_TYPE, 0);
    }
    if (sp[1].p) {
        r = rd(sp[1]);
        if (!cr_int(&r, &get) || get < 0)
            return reply(S_CBOR_TYPE, 0);
        if (len >= 0)
            return reply(S_INVALID_PAR, 0);
        if (get > MAX_FRAG)
            return reply(S_INVALID_LEN, 0);
        const uint8_t *p;
        size_t bn = blob_get(&p);
        if ((size_t)off > bn)
            return reply(S_INVALID_PAR, 0);
        size_t k = bn - off < (size_t)get ? bn - off : (size_t)get;
        cw_t w = {out + 1, 0, sizeof out - 1};
        cw_map(&w, 1);
        cw_int(&w, 1);
        cw_bytes(&w, p + off, k);
        return reply(S_OK, w.n);
    }
    const uint8_t *p;
    size_t pn;
    r = rd(sp[2]);
    if (!cr_bytes(&r, &p, &pn))
        return reply(S_CBOR_TYPE, 0);
    if (pn > MAX_FRAG)
        return reply(S_INVALID_LEN, 0);
    if (off == 0) {
        if (len < 0)
            return reply(S_INVALID_PAR, 0);
        if (len > BLOB_MAX)
            return reply(S_BLOB_FULL, 0);
        if (len < 17)
            return reply(S_INVALID_PAR, 0);
        blob_want = len;
        blob_next = 0;
    } else if (len >= 0) {
        return reply(S_INVALID_PAR, 0);
    }
    if ((size_t)off != blob_next || !blob_want)
        return reply(S_INVALID_SEQ, 0);
    if (blob_next + pn > blob_want)
        return reply(S_INVALID_PAR, 0);
    memcpy(blob_buf + blob_next, p, pn);
    blob_next += pn;
    if (blob_next == blob_want) {
        uint8_t h[32];
        cr_sha256(blob_buf, blob_want - 16, h);
        size_t w = blob_want;
        blob_want = 0;
        if (!cr_eq(h, blob_buf + w - 16, 16))
            return reply(S_INTEGRITY, 0);
        if (!store_blob_put(blob_buf, w))
            return reply(S_OTHER, 0);
    }
    reply(S_OK, 0);
}

static size_t info(cw_t *w) {
    cw_map(w, 11);
    cw_int(w, 1);
    cw_array(w, 3);
    cw_text(w, "U2F_V2");
    cw_text(w, "FIDO_2_0");
    cw_text(w, "FIDO_2_1");
    cw_int(w, 2);
    cw_array(w, 3);
    cw_text(w, "credProtect");
    cw_text(w, "hmac-secret");
    cw_text(w, "largeBlobKey");
    cw_int(w, 3);
    static const uint8_t aaguid[16];
    cw_bytes(w, aaguid, 16);
    cw_int(w, 4);
    cw_map(w, 6);
    cw_text(w, "rk");
    cw_bool(w, true);
    cw_text(w, "up");
    cw_bool(w, true);
    cw_text(w, "uv");
    cw_bool(w, true);
    cw_text(w, "plat");
    cw_bool(w, false);
    cw_text(w, "largeBlobs");
    cw_bool(w, true);
    cw_text(w, "makeCredUvNotRqd");
    cw_bool(w, true);
    cw_int(w, 5);
    cw_int(w, HID_MAX_MSG);
    cw_int(w, 6);
    cw_array(w, 2);
    cw_int(w, 2);
    cw_int(w, 1);
    cw_int(w, 7);
    cw_int(w, 8);
    cw_int(w, 8);
    cw_int(w, CRED_ID_LEN);
    cw_int(w, 9);
    cw_array(w, 1);
    cw_text(w, "usb");
    cw_int(w, 10);
    cw_array(w, 1);
    cw_map(w, 2);
    cw_text(w, "alg");
    cw_int(w, -7);
    cw_text(w, "type");
    cw_text(w, "public-key");
    cw_int(w, 11);
    cw_int(w, BLOB_MAX);
    return w->n;
}

void u2f_msg(const uint8_t *d, size_t n);
void u2f_tick(void);
bool ctap_check_id(const uint8_t *id, size_t n, const uint8_t rp_hash[32]) { return check_id(id, n, rp_hash); }
void ctap_make_id(uint8_t id[CRED_ID_LEN], const uint8_t rp_hash[32]) { make_id(id, rp_hash, 0); }
bool ctap_cred_key(const uint8_t *id, const uint8_t rp_hash[32], uint8_t priv[32], uint8_t pub[64]) {
    return cred_key(id, rp_hash, priv, pub);
}

static void handle(const hid_msg_t *m) {
    if (mgmt_restoring())
        return hid_error(6);
    if (m->cmd == HID_WINK) {
        wink = true;
        return hid_reply(HID_WINK, NULL, 0);
    }
    if (m->cmd == HID_MSG)
        return u2f_msg(m->data, m->len);
    if (!m->len)
        return reply(S_INVALID_LEN, 0);
    const uint8_t *d = m->data + 1;
    size_t n = m->len - 1;
    if (m->data[0] != C_NEXT)
        ga.n = ga.n && m->data[0] == C_GET ? ga.n : 0;
    switch (m->data[0]) {
    case C_MAKE:
        return make_cred(d, n);
    case C_GET:
        return get_assert(d, n);
    case C_NEXT:
        return get_next();
    case C_INFO: {
        cw_t w = {out + 1, 0, sizeof out - 1};
        return reply(S_OK, info(&w));
    }
    case C_PIN:
        return client_pin(d, n);
    case C_RESET:
        return reset();
    case C_SELECT:
        return reply(up_status(ask(PK_PASSKEY, 0)), 0);
    case C_BLOBS:
        return blobs(d, n);
    }
    reply(S_INVALID_CMD, 0);
}

void ctap_core1(void) {
    multicore_lockout_victim_init();
    cr_init();
    bootsel_block();
    store_init();
    totp_init();
    bootsel_unblock();
    pgp_init();
    new_ka();
    while (true) {
        const hid_msg_t *m = hid_poll();
        if (m) {
            bootsel_block();
            handle(m);
            bootsel_unblock();
        } else {
            busy_wait_us(300);
        }
        u2f_tick();
        mgmt_tick();
        pgp_tick();
    }
}
