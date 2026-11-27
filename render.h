#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "font.h"
#include "lcd.h"

typedef struct {
    float cx, cy, rx, ry;
} ell_t;

typedef struct {
    float v[6], r, n[3][3], u[3][2], len[3];
} tri_t;

typedef struct {
    float p[12][2];
    int n;
    float hw;
} poly_t;

uint16_t r_mix(uint16_t a, uint16_t b, float t);
void r_clear(uint16_t *f, uint16_t c);
void r_ellipse(uint16_t *f, const ell_t *e, const ell_t *clip, uint16_t c, float alpha);
void r_ell_fill(uint16_t *f, const ell_t *e, float grow, const ell_t *clip, float ly, uint16_t c, float alpha);
void r_lids(uint16_t *f, const ell_t *e, int x0, int n, const float *u, const float *l, uint16_t c);
void r_tri_init(tri_t *t, float r);
void r_triangle(uint16_t *f, const tri_t *t, const ell_t *occ, uint16_t c);
void r_stroke(uint16_t *f, const poly_t *l, uint16_t c, float alpha);
void r_rect(uint16_t *f, int x0, int y0, int x1, int y1, uint16_t c);
int r_text(uint16_t *f, int x, int y, const char *s, int n, int k, int cx0, int cx1, uint16_t c);
