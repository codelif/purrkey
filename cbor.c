#include "cbor.h"

#include <string.h>

void cw_raw(cw_t *w, const void *d, size_t n) {
    if (w->err || w->n + n > w->cap) {
        w->err = true;
        return;
    }
    memcpy(w->p + w->n, d, n);
    w->n += n;
}

void cw_head(cw_t *w, uint8_t major, uint64_t v) {
    uint8_t h[9];
    int n;
    major <<= 5;
    if (v < 24) {
        h[0] = major | v, n = 1;
    } else if (v < 0x100) {
        h[0] = major | 24, h[1] = v, n = 2;
    } else if (v < 0x10000) {
        h[0] = major | 25, h[1] = v >> 8, h[2] = v, n = 3;
    } else if (v < 0x100000000ull) {
        h[0] = major | 26, n = 5;
        for (int i = 0; i < 4; i++)
            h[1 + i] = v >> (24 - 8 * i);
    } else {
        h[0] = major | 27, n = 9;
        for (int i = 0; i < 8; i++)
            h[1 + i] = v >> (56 - 8 * i);
    }
    cw_raw(w, h, n);
}

void cw_int(cw_t *w, int64_t v) {
    if (v < 0)
        cw_head(w, 1, (uint64_t)(-1 - v));
    else
        cw_head(w, 0, v);
}

void cw_bytes(cw_t *w, const void *d, size_t n) {
    cw_head(w, 2, n);
    cw_raw(w, d, n);
}

void cw_text(cw_t *w, const char *s) {
    size_t n = strlen(s);
    cw_head(w, 3, n);
    cw_raw(w, s, n);
}

void cw_bool(cw_t *w, bool b) {
    uint8_t v = b ? 0xf5 : 0xf4;
    cw_raw(w, &v, 1);
}

int cr_major(cr_t *r) { return r->err || r->p >= r->end ? -1 : *r->p >> 5; }

bool cr_head(cr_t *r, uint8_t *major, uint64_t *v) {
    if (r->err || r->p >= r->end)
        return r->err = true, false;
    uint8_t b = *r->p++, ai = b & 31;
    *major = b >> 5;
    if (ai < 24) {
        *v = ai;
        return true;
    }
    if (ai > 27)
        return r->err = true, false;
    int n = 1 << (ai - 24);
    if (r->end - r->p < n)
        return r->err = true, false;
    *v = 0;
    while (n--)
        *v = *v << 8 | *r->p++;
    return true;
}

bool cr_int(cr_t *r, int64_t *v) {
    uint8_t m;
    uint64_t u;
    if (!cr_head(r, &m, &u) || m > 1 || u > INT64_MAX)
        return r->err = true, false;
    *v = m ? -1 - (int64_t)u : (int64_t)u;
    return true;
}

static bool str(cr_t *r, uint8_t want, const uint8_t **d, size_t *n) {
    uint8_t m;
    uint64_t u;
    if (!cr_head(r, &m, &u) || m != want || u > (uint64_t)(r->end - r->p))
        return r->err = true, false;
    *d = r->p;
    *n = u;
    r->p += u;
    return true;
}

bool cr_bytes(cr_t *r, const uint8_t **d, size_t *n) { return str(r, 2, d, n); }

bool cr_text(cr_t *r, const char **s, size_t *n) { return str(r, 3, (const uint8_t **)s, n); }

bool cr_bool(cr_t *r, bool *b) {
    uint8_t m;
    uint64_t u;
    if (!cr_head(r, &m, &u) || m != 7 || (u != 20 && u != 21))
        return r->err = true, false;
    *b = u == 21;
    return true;
}

static bool cnt(cr_t *r, uint8_t want, size_t *n) {
    uint8_t m;
    uint64_t u;
    if (!cr_head(r, &m, &u) || m != want || u > 1024)
        return r->err = true, false;
    *n = u;
    return true;
}

bool cr_map(cr_t *r, size_t *n) { return cnt(r, 5, n); }

bool cr_array(cr_t *r, size_t *n) { return cnt(r, 4, n); }

static bool skip(cr_t *r, int depth) {
    uint8_t m;
    uint64_t u;
    if (depth > 8 || !cr_head(r, &m, &u))
        return r->err = true, false;
    switch (m) {
    case 2:
    case 3:
        if (u > (uint64_t)(r->end - r->p))
            return r->err = true, false;
        r->p += u;
        return true;
    case 4:
    case 5:
        if (u > 1024)
            return r->err = true, false;
        for (uint64_t i = 0; i < u * (m == 5 ? 2 : 1); i++)
            if (!skip(r, depth + 1))
                return false;
        return true;
    case 6:
        return skip(r, depth + 1);
    }
    return true;
}

bool cr_skip(cr_t *r) { return skip(r, 0); }

bool cr_texteq(const char *s, size_t n, const char *lit) { return strlen(lit) == n && !memcmp(s, lit, n); }
