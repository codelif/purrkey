#include "mgmt.h"

#include <string.h>

#include "bootsel.h"
#include "crypto.h"
#include "hardware/sync.h"
#include "link.h"
#include "pico/time.h"
#include "proto.h"
#include "store.h"

uint8_t ctap_ask(uint8_t kind, uint32_t hold, bool hid);
void ctap_ask_abort(void);

#define SESSION_US 60000000ull
#define RESTORE_WINDOW_US 10000000ull

static struct {
    volatile uint8_t state;
    uint8_t req[PROTO_MAX + 1], rep[PROTO_MAX + 1];
    size_t req_n, rep_n;
} job;

void mgmt_submit(const uint8_t *p, size_t n) {
    if (p[0] == P_MG_CANCEL) {
        if (job.state == 1)
            ctap_ask_abort();
        return;
    }
    if (job.state || n > sizeof job.req) {
        cat_mg_result_t r = {MG_BUSY, 0};
        link_send(P_MG_RESULT, &r, sizeof r);
        return;
    }
    memcpy(job.req, p, n);
    job.req_n = n;
    __dmb();
    job.state = 1;
}

void mgmt_ui(void) {
    if (job.state != 2)
        return;
    __dmb();
    link_send(job.rep[0], job.rep + 1, job.rep_n - 1);
    job.state = 0;
}

enum { S_NONE, S_BACKUP, S_RESTORE };

static struct {
    uint8_t mode;
    uint8_t ek[32], mk[32];
    uint64_t at, sectors;
    int cur;
    uint32_t got;
    bool wiped;
} ss;

static uint8_t sec_buf[4096];

bool mgmt_restoring(void) { return ss.mode == S_RESTORE; }

static void end_session(void) {
    if (ss.mode == S_RESTORE && ss.wiped)
        store_reload();
    cr_wipe(&ss, sizeof ss);
    cr_wipe(sec_buf, sizeof sec_buf);
}

static void out(uint8_t type, const void *p, size_t n) {
    job.rep[0] = type;
    memcpy(job.rep + 1, p, n);
    job.rep_n = n + 1;
}

static void result(uint8_t status, uint8_t prompt) {
    cat_mg_result_t r = {status, prompt};
    out(P_MG_RESULT, &r, sizeof r);
}

static void chunk_mac(uint16_t chunk, const uint8_t *ct, uint8_t mac[16]) {
    uint8_t m[32];
    cr_hmac2(ss.mk, 32, &chunk, 2, ct, BK_CHUNK, m);
    memcpy(mac, m, 16);
}

static void begin(const uint8_t *d, size_t n, uint8_t mode) {
    if (n != 64)
        return result(MG_BADARG, 0);
    if (mode == S_RESTORE && time_us_64() > RESTORE_WINDOW_US)
        return result(MG_TOOLATE, 0);
    end_session();
    uint8_t priv[32], z[32];
    cat_bk_key_t k = {0};
    if (!cr_p256_new(priv, k.pub) || !cr_p256_ecdh(priv, d, z)) {
        cr_wipe(priv, 32);
        return result(MG_BADARG, 0);
    }
    cr_wipe(priv, 32);
    uint8_t r = ctap_ask(mode == S_RESTORE ? PK_IMPORT : PK_EXPORT, mode == S_RESTORE ? 3000 : 800, false);
    if (r != PR_APPROVE) {
        cr_wipe(z, 32);
        return result(MG_DENIED, r);
    }
    cr_hkdf(z, 32, mode == S_RESTORE ? "purrkey restore enc" : "purrkey backup enc", ss.ek);
    cr_hkdf(z, 32, mode == S_RESTORE ? "purrkey restore mac" : "purrkey backup mac", ss.mk);
    cr_wipe(z, 32);
    ss.mode = mode;
    ss.at = time_us_64();
    ss.cur = -1;
    if (mode == S_BACKUP)
        for (int s = 0; s < STORE_SECTORS; s++)
            if (store_sector_backed(s) && !store_sector_blank(s))
                ss.sectors |= 1ull << s;
    k.sectors = ss.sectors;
    out(P_BK_KEY, &k, sizeof k);
}

static void bk_read(const uint8_t *d, size_t n) {
    uint16_t c;
    if (ss.mode != S_BACKUP)
        return result(MG_NOSESSION, 0);
    if (n != 2)
        return result(MG_BADARG, 0);
    memcpy(&c, d, 2);
    int s = c / BK_CHUNKS_PER_SEC;
    if (s >= STORE_SECTORS || !(ss.sectors >> s & 1))
        return result(MG_BADARG, 0);
    cat_bk_data_t o = {.chunk = c};
    cr_aes_ctr(ss.ek, (uint32_t)c * (BK_CHUNK / 16), store_sector(s) + c % BK_CHUNKS_PER_SEC * BK_CHUNK, BK_CHUNK,
               o.ct);
    chunk_mac(c, o.ct, o.mac);
    ss.at = time_us_64();
    out(P_BK_DATA, &o, sizeof o);
}

static void rs_write(const uint8_t *d, size_t n) {
    cat_bk_data_t in;
    if (ss.mode != S_RESTORE)
        return result(MG_NOSESSION, 0);
    if (n != sizeof in)
        return result(MG_BADARG, 0);
    memcpy(&in, d, sizeof in);
    uint8_t mac[16];
    chunk_mac(in.chunk, in.ct, mac);
    if (!cr_eq(mac, in.mac, 16))
        return result(MG_MAC, 0);
    int s = in.chunk / BK_CHUNKS_PER_SEC, k = in.chunk % BK_CHUNKS_PER_SEC;
    if (s >= STORE_SECTORS || !store_sector_backed(s))
        return result(MG_BADARG, 0);
    if (k == 0) {
        ss.cur = s;
        ss.got = 0;
    } else if (s != ss.cur || (uint32_t)k != ss.got) {
        return result(MG_BADARG, 0);
    }
    if (!ss.wiped) {
        store_erase_all();
        ss.wiped = true;
    }
    cr_aes_ctr(ss.ek, (uint32_t)in.chunk * (BK_CHUNK / 16), in.ct, BK_CHUNK, sec_buf + k * BK_CHUNK);
    ss.at = time_us_64();
    if (++ss.got == BK_CHUNKS_PER_SEC) {
        store_sector_put(s, sec_buf);
        ss.sectors |= 1ull << s;
        ss.cur = -1;
        ss.got = 0;
    }
    result(MG_OK, 0);
}

static void rs_end(void) {
    if (ss.mode != S_RESTORE)
        return result(MG_NOSESSION, 0);
    bool ok = ss.wiped && ss.cur < 0 && (ss.sectors & 1);
    end_session();
    result(ok ? MG_OK : MG_BADARG, 0);
}

static void pk_list(const uint8_t *d, size_t n) {
    uint16_t from;
    if (n != 2)
        return result(MG_BADARG, 0);
    memcpy(&from, d, 2);
    for (int i = from; i < STORE_SLOTS; i++) {
        const slot_t *s = store_slot(i);
        if (!s)
            continue;
        cat_pk_item_t it = {.idx = i, .seq = s->seq};
        memcpy(it.id8, s->id + 1, 8);
        it.rp_len = s->rp_len > 64 ? 64 : s->rp_len;
        it.name_len = s->name_len > 63 ? 63 : s->name_len;
        it.disp_len = s->disp_len > 63 ? 63 : s->disp_len;
        char *t = it.text;
        memcpy(t, s->rp, it.rp_len), t += it.rp_len;
        memcpy(t, s->name, it.name_len), t += it.name_len;
        memcpy(t, s->disp, it.disp_len), t += it.disp_len;
        return out(P_PK_ITEM, &it, t - (char *)&it);
    }
    out(P_PK_END, NULL, 0);
}

static void pk_delete(const uint8_t *d, size_t n) {
    cat_pk_delete_t q;
    if (n != sizeof q)
        return result(MG_BADARG, 0);
    memcpy(&q, d, sizeof q);
    const slot_t *s = q.idx < STORE_SLOTS ? store_slot(q.idx) : NULL;
    if (!s || memcmp(s->id + 1, q.id8, 8))
        return result(MG_GONE, 0);
    uint8_t r = ctap_ask(PK_DELETE, 0, false);
    if (r != PR_APPROVE)
        return result(MG_DENIED, r);
    result(store_del(q.idx) ? MG_OK : MG_FLASH, 0);
}

static void run(const uint8_t *p, size_t n) {
    const uint8_t *d = p + 1;
    n--;
    switch (p[0]) {
    case P_PK_LIST:
        return pk_list(d, n);
    case P_PK_DELETE:
        return pk_delete(d, n);
    case P_BK_BEGIN:
        return begin(d, n, S_BACKUP);
    case P_BK_READ:
        return bk_read(d, n);
    case P_BK_END:
        end_session();
        return result(MG_OK, 0);
    case P_RS_BEGIN:
        return begin(d, n, S_RESTORE);
    case P_RS_WRITE:
        return rs_write(d, n);
    case P_RS_END:
        return rs_end();
    }
    result(MG_BADARG, 0);
}

void mgmt_tick(void) {
    if (ss.mode && time_us_64() - ss.at > SESSION_US) {
        bootsel_block();
        end_session();
        bootsel_unblock();
    }
    if (job.state != 1)
        return;
    __dmb();
    bootsel_block();
    run(job.req, job.req_n);
    bootsel_unblock();
    __dmb();
    job.state = 2;
}
