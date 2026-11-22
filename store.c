#include "store.h"

#include <string.h>

#include "crypto.h"
#include "hardware/flash.h"
#include "hardware/sync.h"

#define SEC FLASH_SECTOR_SIZE
#define BASE (PICO_FLASH_SIZE_BYTES - SEC - 256 * 1024)
#define S_MASTER 0
#define S_JDATA 1
#define S_JHDR 2
#define S_BLOB 3
#define S_SLOTS 5
#define PER_SEC (SEC / 512)
#define M_MASTER 0x6d6b7270u
#define M_JOURNAL 0x6a6b7270u
#define M_SLOT 0x736b7270u
#define M_BLOB 0x626b7270u

_Static_assert(sizeof(slot_t) <= 512, "slot fits");
_Static_assert(S_SLOTS + STORE_SLOTS / PER_SEC <= 64, "region fits");

typedef struct {
    uint32_t magic, version;
    uint8_t master[32];
    uint32_t crc;
} master_t;

typedef struct {
    uint32_t magic, target, crc;
} jhdr_t;

typedef struct {
    uint32_t magic, len;
} blobhdr_t;

static uint8_t page[SEC];
static uint8_t master[32];
static uint32_t next_seq;

static const uint8_t *at(int s) { return (const uint8_t *)(XIP_BASE + BASE + s * SEC); }

static uint32_t crc32(const void *d, size_t n) {
    const uint8_t *p = d;
    uint32_t c = ~0u;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++)
            c = c >> 1 ^ (0xedb88320u & -(c & 1));
    }
    return ~c;
}

static void raw_write(int s, const uint8_t *d, size_t n) {
    uint32_t irq = save_and_disable_interrupts();
    flash_range_erase(BASE + s * SEC, SEC);
    if (n)
        flash_range_program(BASE + s * SEC, d, (n + FLASH_PAGE_SIZE - 1) & ~(FLASH_PAGE_SIZE - 1));
    restore_interrupts(irq);
}

static void write_sector(int s, const uint8_t *d) {
    jhdr_t h = {M_JOURNAL, s, crc32(d, SEC)};
    uint8_t hp[FLASH_PAGE_SIZE] = {0};
    memcpy(hp, &h, sizeof h);
    raw_write(S_JHDR, NULL, 0);
    raw_write(S_JDATA, d, SEC);
    raw_write(S_JHDR, hp, sizeof hp);
    raw_write(s, d, SEC);
    raw_write(S_JHDR, NULL, 0);
}

static uint32_t slot_crc(const slot_t *s) { return crc32(s, offsetof(slot_t, crc)); }

static bool valid(const slot_t *s) { return s->magic == M_SLOT && s->crc == slot_crc(s); }

const slot_t *store_slot(int i) {
    const slot_t *s = (const slot_t *)(at(S_SLOTS + i / PER_SEC) + (i % PER_SEC) * 512);
    return i >= 0 && i < STORE_SLOTS && valid(s) ? s : NULL;
}

bool store_set_master(const uint8_t m[32]) {
    memset(page, 0xff, FLASH_PAGE_SIZE);
    master_t *mr = (master_t *)page;
    mr->magic = M_MASTER;
    mr->version = 1;
    memcpy(mr->master, m, 32);
    mr->crc = crc32(mr, offsetof(master_t, crc));
    raw_write(S_MASTER, page, FLASH_PAGE_SIZE);
    cr_wipe(page, FLASH_PAGE_SIZE);
    memcpy(master, m, 32);
    return true;
}

bool store_init(void) {
    const jhdr_t *j = (const jhdr_t *)at(S_JHDR);
    if (j->magic == M_JOURNAL && j->target >= S_SLOTS && j->target < 64 && crc32(at(S_JDATA), SEC) == j->crc) {
        memcpy(page, at(S_JDATA), SEC);
        raw_write(j->target, page, SEC);
        raw_write(S_JHDR, NULL, 0);
    }
    const master_t *m = (const master_t *)at(S_MASTER);
    if (m->magic == M_MASTER && m->crc == crc32(m, offsetof(master_t, crc))) {
        memcpy(master, m->master, 32);
    } else {
        uint8_t n[32];
        cr_random(n, 32);
        store_set_master(n);
        cr_wipe(n, 32);
    }
    for (int i = 0; i < STORE_SLOTS; i++) {
        const slot_t *s = store_slot(i);
        if (s && s->seq >= next_seq)
            next_seq = s->seq + 1;
    }
    return true;
}

const uint8_t *store_master(void) { return master; }

int store_find(const uint8_t rp_hash[32], const uint8_t *uid, size_t uid_len) {
    for (int i = 0; i < STORE_SLOTS; i++) {
        const slot_t *s = store_slot(i);
        if (s && !memcmp(s->rp_hash, rp_hash, 32) && s->uid_len == uid_len && !memcmp(s->uid, uid, uid_len))
            return i;
    }
    return -1;
}

int store_free_slot(void) {
    for (int i = 0; i < STORE_SLOTS; i++)
        if (!store_slot(i))
            return i;
    return -1;
}

int store_count(void) {
    int n = 0;
    for (int i = 0; i < STORE_SLOTS; i++)
        n += store_slot(i) != NULL;
    return n;
}

static bool rewrite(int i, const slot_t *s) {
    int sec = S_SLOTS + i / PER_SEC;
    memcpy(page, at(sec), SEC);
    uint8_t *dst = page + (i % PER_SEC) * 512;
    memset(dst, 0xff, 512);
    if (s)
        memcpy(dst, s, sizeof *s);
    write_sector(sec, page);
    return s ? store_slot(i) != NULL : store_slot(i) == NULL;
}

bool store_put(int i, slot_t *s) {
    if (i < 0 || i >= STORE_SLOTS)
        return false;
    s->magic = M_SLOT;
    s->seq = next_seq++;
    s->crc = slot_crc(s);
    return rewrite(i, s);
}

bool store_del(int i) { return i >= 0 && i < STORE_SLOTS && rewrite(i, NULL); }

size_t store_blob(const uint8_t **p) {
    const blobhdr_t *h = (const blobhdr_t *)at(S_BLOB);
    if (h->magic != M_BLOB || h->len > BLOB_MAX)
        return 0;
    *p = at(S_BLOB) + sizeof *h;
    return h->len;
}

bool store_blob_put(const uint8_t *p, size_t n) {
    if (n > BLOB_MAX)
        return false;
    static uint8_t two[2 * SEC];
    memset(two, 0xff, sizeof two);
    blobhdr_t h = {M_BLOB, n};
    memcpy(two, &h, sizeof h);
    memcpy(two + sizeof h, p, n);
    raw_write(S_BLOB + 1, two + SEC, SEC);
    raw_write(S_BLOB, two, SEC);
    return true;
}

bool store_wipe(void) {
    for (int s = S_JDATA; s < 64; s++) {
        bool blank = true;
        for (int k = 0; k < SEC && blank; k += 4)
            blank = *(const uint32_t *)(at(s) + k) == 0xffffffffu;
        if (!blank)
            raw_write(s, NULL, 0);
    }
    uint8_t n[32];
    cr_random(n, 32);
    store_set_master(n);
    cr_wipe(n, 32);
    next_seq = 0;
    return true;
}

bool store_sector_backed(int s) { return s == S_MASTER || (s >= S_BLOB && s < S_SLOTS + STORE_SLOTS / PER_SEC); }

const uint8_t *store_sector(int s) { return at(s); }

bool store_sector_blank(int s) {
    for (int k = 0; k < SEC; k += 4)
        if (*(const uint32_t *)(at(s) + k) != 0xffffffffu)
            return false;
    return true;
}

void store_sector_put(int s, const uint8_t *d) { raw_write(s, d, SEC); }

void store_erase_all(void) {
    for (int s = 0; s < STORE_SECTORS; s++)
        if (!store_sector_blank(s))
            raw_write(s, NULL, 0);
}

void store_reload(void) {
    next_seq = 0;
    store_init();
}
