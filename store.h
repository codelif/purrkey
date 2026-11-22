#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define STORE_SLOTS 256
#define CRED_ID_LEN 34
#define BLOB_MAX 4096

typedef struct {
    uint32_t magic, seq;
    uint8_t id[CRED_ID_LEN];
    uint8_t rp_hash[32];
    uint8_t prot, rp_len, uid_len, name_len, disp_len, pad[3];
    char rp[64];
    uint8_t uid[64];
    char name[64], disp[64];
    uint32_t crc;
} slot_t;

bool store_init(void);
const uint8_t *store_master(void);
const slot_t *store_slot(int i);
int store_find(const uint8_t rp_hash[32], const uint8_t *uid, size_t uid_len);
int store_free_slot(void);
bool store_put(int i, slot_t *s);
bool store_del(int i);
int store_count(void);
size_t store_blob(const uint8_t **p);
bool store_blob_put(const uint8_t *p, size_t n);
bool store_wipe(void);
bool store_set_master(const uint8_t m[32]);
#define STORE_SECTORS 64
bool store_sector_backed(int s);
const uint8_t *store_sector(int s);
bool store_sector_blank(int s);
void store_sector_put(int s, const uint8_t *d);
void store_erase_all(void);
void store_reload(void);
