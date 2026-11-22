#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t *p;
    size_t n, cap;
    bool err;
} cw_t;

void cw_head(cw_t *w, uint8_t major, uint64_t v);
void cw_int(cw_t *w, int64_t v);
void cw_bytes(cw_t *w, const void *d, size_t n);
void cw_text(cw_t *w, const char *s);
void cw_bool(cw_t *w, bool b);
void cw_raw(cw_t *w, const void *d, size_t n);
#define cw_map(w, n) cw_head(w, 5, n)
#define cw_array(w, n) cw_head(w, 4, n)

typedef struct {
    const uint8_t *p, *end;
    bool err;
} cr_t;

int cr_major(cr_t *r);
bool cr_head(cr_t *r, uint8_t *major, uint64_t *v);
bool cr_int(cr_t *r, int64_t *v);
bool cr_bytes(cr_t *r, const uint8_t **d, size_t *n);
bool cr_text(cr_t *r, const char **s, size_t *n);
bool cr_bool(cr_t *r, bool *b);
bool cr_map(cr_t *r, size_t *n);
bool cr_array(cr_t *r, size_t *n);
bool cr_skip(cr_t *r);
bool cr_texteq(const char *s, size_t n, const char *lit);
