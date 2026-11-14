#include "tune.h"

#include <string.h>

#include "hardware/flash.h"
#include "pico/flash.h"
#include "pico/stdlib.h"

#define MAGIC 0x434154u
#define OFFSET (PICO_FLASH_SIZE_BYTES - FLASH_SECTOR_SIZE)

typedef struct {
    const char *name;
    float def, lo, hi;
} meta_t;

static const meta_t meta[T_COUNT] = {
#define X(id, name, def, lo, hi) {name, def, lo, hi},
    TUNE_LIST(X)
#undef X
};

float tune[T_COUNT];

typedef struct {
    uint32_t magic, layout, count;
    float v[T_COUNT];
    uint32_t sum;
} blob_t;

static uint32_t fnv(const void *p, size_t n, uint32_t h) {
    const uint8_t *b = p;
    while (n--)
        h = (h ^ *b++) * 16777619u;
    return h;
}

static uint32_t layout(void) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < T_COUNT; i++)
        h = fnv(meta[i].name, strlen(meta[i].name) + 1, h);
    return h;
}

void tune_reset(void) {
    for (int i = 0; i < T_COUNT; i++)
        tune[i] = meta[i].def;
}

void tune_load(void) {
    tune_reset();
    const blob_t *b = (const blob_t *)(XIP_BASE + OFFSET);
    if (b->magic != MAGIC || b->layout != layout() || b->count != T_COUNT ||
        b->sum != fnv(b, offsetof(blob_t, sum), 2166136261u))
        return;
    for (int i = 0; i < T_COUNT; i++)
        tune_set(i, b->v[i]);
}

static uint8_t page[FLASH_PAGE_SIZE * ((sizeof(blob_t) + FLASH_PAGE_SIZE - 1) / FLASH_PAGE_SIZE)];

static void write_flash(void *arg) {
    (void)arg;
    flash_range_erase(OFFSET, FLASH_SECTOR_SIZE);
    flash_range_program(OFFSET, page, sizeof page);
}

bool tune_save(void) {
    blob_t b = {MAGIC, layout(), T_COUNT, {0}, 0};
    memcpy(b.v, tune, sizeof b.v);
    b.sum = fnv(&b, offsetof(blob_t, sum), 2166136261u);
    memset(page, 0xFF, sizeof page);
    memcpy(page, &b, sizeof b);
    return flash_safe_execute(write_flash, NULL, 500) == PICO_OK;
}

bool tune_set(int id, float v) {
    if (id < 0 || id >= T_COUNT || v != v)
        return false;
    tune[id] = v < meta[id].lo ? meta[id].lo : v > meta[id].hi ? meta[id].hi : v;
    return true;
}

const char *tune_name(int id) { return meta[id].name; }
float tune_min(int id) { return meta[id].lo; }
float tune_max(int id) { return meta[id].hi; }
