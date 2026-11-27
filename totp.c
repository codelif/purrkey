#include "totp.h"

#include <stddef.h>
#include <string.h>

#include "crypto.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "mbedtls/sha1.h"
#include "mbedtls/sha256.h"
#include "mbedtls/sha512.h"
#include "pico/time.h"

#define SEC FLASH_SECTOR_SIZE
#define BANK (3 * SEC)
#define BASE (PICO_FLASH_SIZE_BYTES - SEC - 256 * 1024 - 2 * SEC - 2 * BANK)
#define MAGIC 0x746b7270u

_Static_assert(sizeof(totp_rec_t) == BK_CHUNK, "one record per transfer chunk");
_Static_assert(sizeof(totp_rec_t) * TOTP_SLOTS == 2 * SEC, "slots fill two sectors");

typedef struct {
    uint32_t magic, seq, crc;
} hdr_t;

static totp_rec_t tab[TOTP_SLOTS] __attribute__((aligned(4)));
static volatile uint32_t tab_seq, time_seq;
static uint32_t seq;
static int cur = -1;
static int64_t sync_ms, sync_us;
static bool synced;

static const uint8_t *bank(int b) { return (const uint8_t *)(XIP_BASE + BASE + b * BANK); }
static const hdr_t *hdr(int b) { return (const hdr_t *)(bank(b) + 2 * SEC); }

static bool bank_ok(int b) {
    const hdr_t *h = hdr(b);
    return h->magic == MAGIC && h->crc == cr_crc32(bank(b), 2 * SEC);
}

void totp_init(void) {
    int best = -1;
    for (int b = 0; b < 2; b++)
        if (bank_ok(b) && (best < 0 || (int32_t)(hdr(b)->seq - hdr(best)->seq) > 0))
            best = b;
    tab_seq++;
    __dmb();
    if (best >= 0) {
        memcpy(tab, bank(best), sizeof tab);
        seq = hdr(best)->seq;
    } else {
        memset(tab, 0, sizeof tab);
    }
    __dmb();
    tab_seq++;
    cur = best;
}

bool totp_get(int i, totp_rec_t *out) {
    if (i < 0 || i >= TOTP_SLOTS)
        return false;
    uint32_t s;
    do {
        while ((s = tab_seq) & 1)
            tight_loop_contents();
        __dmb();
        memcpy(out, &tab[i], sizeof *out);
        __dmb();
    } while (s != tab_seq);
    return out->used == 1;
}

int totp_count(void) {
    int n = 0;
    for (int i = 0; i < TOTP_SLOTS; i++)
        n += tab[i].used == 1;
    return n;
}

uint32_t totp_tag(const totp_rec_t *r) { return cr_crc32(r, sizeof *r); }

int totp_add(const totp_rec_t *r) {
    int free = -1;
    for (int i = 0; i < TOTP_SLOTS; i++) {
        const totp_rec_t *t = &tab[i];
        if (t->used != 1) {
            if (free < 0)
                free = i;
            continue;
        }
        if (t->algo == r->algo && t->secret_len == r->secret_len && cr_eq(t->secret, r->secret, r->secret_len))
            return 0;
    }
    if (free < 0)
        return -1;
    tab_seq++;
    __dmb();
    tab[free] = *r;
    tab[free].used = 1;
    __dmb();
    tab_seq++;
    return 1;
}

bool totp_del(int i) {
    if (i < 0 || i >= TOTP_SLOTS || tab[i].used != 1)
        return false;
    tab_seq++;
    __dmb();
    cr_wipe(&tab[i], sizeof tab[i]);
    __dmb();
    tab_seq++;
    return totp_commit();
}

bool totp_commit(void) {
    static hdr_t h[FLASH_PAGE_SIZE / sizeof(hdr_t)] __attribute__((aligned(4)));
    int b = cur ^ 1;
    if (b < 0 || b > 1)
        b = 0;
    memset(h, 0xff, sizeof h);
    h[0] = (hdr_t){MAGIC, seq + 1, cr_crc32(tab, sizeof tab)};
    uint32_t irq = save_and_disable_interrupts();
    flash_range_erase(BASE + b * BANK, BANK);
    flash_range_program(BASE + b * BANK, (const uint8_t *)tab, sizeof tab);
    flash_range_program(BASE + b * BANK + 2 * SEC, (const uint8_t *)h, sizeof h);
    restore_interrupts(irq);
    if (!bank_ok(b))
        return false;
    seq++;
    cur = b;
    return true;
}

void totp_rollback(void) { totp_init(); }

void totp_time_set(int64_t unix_ms) {
    time_seq++;
    __dmb();
    sync_ms = unix_ms;
    sync_us = time_us_64();
    synced = true;
    __dmb();
    time_seq++;
}

bool totp_time(int64_t *unix_ms) {
    uint32_t s;
    int64_t ms, us;
    bool ok;
    do {
        while ((s = time_seq) & 1)
            tight_loop_contents();
        __dmb();
        ms = sync_ms, us = sync_us, ok = synced;
        __dmb();
    } while (s != time_seq);
    if (ok)
        *unix_ms = ms + ((int64_t)time_us_64() - us) / 1000;
    return ok;
}

static size_t hash(int algo, const uint8_t *a, size_t an, const uint8_t *b, size_t bn, uint8_t *out) {
    if (algo == TA_SHA256) {
        mbedtls_sha256_context c;
        mbedtls_sha256_init(&c);
        mbedtls_sha256_starts(&c, 0);
        mbedtls_sha256_update(&c, a, an);
        mbedtls_sha256_update(&c, b, bn);
        mbedtls_sha256_finish(&c, out);
        mbedtls_sha256_free(&c);
        return 32;
    }
    if (algo == TA_SHA512) {
        mbedtls_sha512_context c;
        mbedtls_sha512_init(&c);
        mbedtls_sha512_starts(&c, 0);
        mbedtls_sha512_update(&c, a, an);
        mbedtls_sha512_update(&c, b, bn);
        mbedtls_sha512_finish(&c, out);
        mbedtls_sha512_free(&c);
        return 64;
    }
    mbedtls_sha1_context c;
    mbedtls_sha1_init(&c);
    mbedtls_sha1_starts(&c);
    mbedtls_sha1_update(&c, a, an);
    mbedtls_sha1_update(&c, b, bn);
    mbedtls_sha1_finish(&c, out);
    mbedtls_sha1_free(&c);
    return 20;
}

static size_t hmac(int algo, const uint8_t *key, size_t kn, const uint8_t msg[8], uint8_t out[64]) {
    size_t blk = algo == TA_SHA512 ? 128 : 64;
    uint8_t k[128] = {0}, pad[128], inner[64];
    if (kn > blk)
        kn = hash(algo, key, kn, NULL, 0, k);
    else
        memcpy(k, key, kn);
    for (size_t i = 0; i < blk; i++)
        pad[i] = k[i] ^ 0x36;
    size_t hn = hash(algo, pad, blk, msg, 8, inner);
    for (size_t i = 0; i < blk; i++)
        pad[i] = k[i] ^ 0x5c;
    hash(algo, pad, blk, inner, hn, out);
    cr_wipe(k, sizeof k);
    cr_wipe(pad, sizeof pad);
    cr_wipe(inner, sizeof inner);
    return hn;
}

uint32_t totp_code(const totp_rec_t *r, int64_t unix_ms, int *left_s) {
    int period = r->period ? r->period : 30, digits = r->digits >= 6 && r->digits <= 8 ? r->digits : 6;
    uint64_t t = (uint64_t)(unix_ms / 1000), ctr = t / period;
    if (left_s)
        *left_s = period - (int)(t % period);
    uint8_t msg[8], mac[64];
    for (int i = 7; i >= 0; i--, ctr >>= 8)
        msg[i] = ctr;
    size_t n = hmac(r->algo, r->secret, r->secret_len, msg, mac);
    int o = mac[n - 1] & 15;
    uint32_t v = (uint32_t)(mac[o] & 0x7f) << 24 | mac[o + 1] << 16 | mac[o + 2] << 8 | mac[o + 3];
    cr_wipe(mac, sizeof mac);
    uint32_t mod = 1;
    while (digits--)
        mod *= 10;
    return v % mod;
}
