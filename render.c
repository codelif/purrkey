#include "render.h"

#include <math.h>
#include <stdbool.h>

static inline float clampf(float v, float a, float b) { return v < a ? a : v > b ? b : v; }

static inline uint16_t blend(uint16_t a, uint16_t b, int t) {
    int ra = a >> 11, ga = (a >> 5) & 63, ba = a & 31;
    int rb = b >> 11, gb = (b >> 5) & 63, bb = b & 31;
    return ((ra + (((rb - ra) * t) >> 8)) << 11) | ((ga + (((gb - ga) * t) >> 8)) << 5) | (ba + (((bb - ba) * t) >> 8));
}

static inline uint16_t *px(uint16_t *f, int x, int y) { return &f[x * NAT_W + NAT_W - 1 - y]; }

static inline void plot(uint16_t *f, int x, int y, uint16_t c, float cov) {
    uint16_t *p = px(f, x, y);
    *p = cov >= 0.996f ? c : blend(*p, c, (int)(cov * 256));
}

static void run(uint16_t *f, int y, int xa, int xb, uint16_t c, float alpha) {
    if (xa > xb)
        return;
    uint16_t *p = px(f, xa, y);
    int n = xb - xa + 1;
    if (alpha >= 0.996f) {
        for (; n; n--, p += NAT_W)
            *p = c;
    } else {
        int a = alpha * 256;
        for (; n; n--, p += NAT_W)
            *p = blend(*p, c, a);
    }
}

uint16_t r_mix(uint16_t a, uint16_t b, float t) { return blend(a, b, (int)(clampf(t, 0, 1) * 256)); }

void r_clear(uint16_t *f, uint16_t c) {
    uint32_t v = c | (uint32_t)c << 16, *p = (uint32_t *)f;
    for (int i = 0; i < NAT_W * NAT_H / 2; i++)
        p[i] = v;
}

typedef struct {
    float cx, cy, irx, iry, irx2, iry2, m;
} ellk_t;

static inline void ellk(ellk_t *k, const ell_t *e) {
    k->cx = e->cx;
    k->cy = e->cy;
    k->irx = 1 / e->rx;
    k->iry = 1 / e->ry;
    k->irx2 = k->irx * k->irx;
    k->iry2 = k->iry * k->iry;
    k->m = fminf(e->rx, e->ry);
}

static inline float sd_ell(const ellk_t *k, float px, float py) {
    float ax = (px - k->cx) * k->irx, ay = (py - k->cy) * k->iry;
    float k0 = sqrtf(ax * ax + ay * ay), k1 = sqrtf(ax * ax * k->irx2 + ay * ay * k->iry2);
    return k1 > 1e-6f ? k0 * (k0 - 1) / k1 : -k->m;
}

static bool ell_span(float y, const ell_t *e, float g, float *lo, float *hi) {
    float r = e->ry + g, w = e->rx + g;
    if (r <= 0 || w <= 0)
        return false;
    float t = (y - e->cy) / r;
    if (t * t >= 1)
        return false;
    w *= sqrtf(1 - t * t);
    *lo = e->cx - w;
    *hi = e->cx + w;
    return true;
}

void r_ell_fill(uint16_t *f, const ell_t *e, float grow, const ell_t *clip, float ly, uint16_t c, float alpha) {
    if (e->rx <= 0 || e->ry <= 0)
        return;
    ellk_t ke, kc;
    ellk(&ke, e);
    if (clip)
        ellk(&kc, clip);
    int y0 = fmaxf(floorf(e->cy - e->ry - grow - 2), 0);
    int y1 = fminf(fminf(ceilf(e->cy + e->ry + grow + 2), LCD_H - 1), floorf(ly + 1));
    for (int y = y0; y <= y1; y++) {
        float olo, ohi, ilo = 1, ihi = 0, clo, chi;
        if (!ell_span(y, e, grow + 1.5f, &olo, &ohi))
            continue;
        bool solid = y < ly - 0.5f && ell_span(y, e, grow - 2, &ilo, &ihi);
        if (clip) {
            if (!ell_span(y, clip, 1.5f, &clo, &chi))
                continue;
            olo = fmaxf(olo, clo);
            ohi = fminf(ohi, chi);
            if (solid && ell_span(y, clip, -2, &clo, &chi)) {
                ilo = fmaxf(ilo, clo);
                ihi = fminf(ihi, chi);
            } else {
                solid = false;
            }
        }
        int x0 = fmaxf(ceilf(olo), 0), x1 = fminf(floorf(ohi), LCD_W - 1);
        int sa = x1 + 1, sb = x1;
        if (solid && ilo <= ihi) {
            sa = fmaxf(ceilf(ilo), x0);
            sb = fminf(floorf(ihi), x1);
            if (sa > sb)
                sa = x1 + 1, sb = x1;
        }
        for (int x = x0; x <= x1; x++) {
            if (x == sa) {
                run(f, y, sa, sb, c, alpha);
                x = sb;
                continue;
            }
            float d = sd_ell(&ke, x, y) - grow;
            if (clip)
                d = fmaxf(d, sd_ell(&kc, x, y));
            d = fmaxf(d, y - ly);
            float cov = 0.5f - d;
            if (cov > 0)
                plot(f, x, y, c, fminf(cov, 1) * alpha);
        }
    }
}

void r_ellipse(uint16_t *f, const ell_t *e, const ell_t *clip, uint16_t c, float alpha) {
    r_ell_fill(f, e, 0, clip, INFINITY, c, alpha);
}

void r_lids(uint16_t *f, const ell_t *e, int x0, int n, const float *u, const float *l, uint16_t c) {
    ellk_t ke;
    ellk(&ke, e);
    float nu[32], nl[32];
    for (int i = 0; i < n; i++) {
        int a = i ? i - 1 : i, b = i < n - 1 ? i + 1 : i;
        float su = (u[b] - u[a]) / (b - a), sl = (l[b] - l[a]) / (b - a);
        nu[i] = 1 / sqrtf(1 + su * su);
        nl[i] = 1 / sqrtf(1 + sl * sl);
    }
    int y0 = fmaxf(floorf(e->cy - e->ry - 3), 0), y1 = fminf(ceilf(e->cy + e->ry + 3), LCD_H - 1);
    for (int y = y0; y <= y1; y++) {
        float lo, hi;
        if (!ell_span(y, e, 2.5f, &lo, &hi))
            continue;
        int xa = fmaxf(fmaxf(ceilf(lo), 0), x0), xb = fminf(fminf(floorf(hi), LCD_W - 1), x0 + n - 1);
        for (int x = xa; x <= xb; x++) {
            int i = x - x0;
            float cu = clampf(0.5f + (u[i] - y) * nu[i], 0, 1), cl = clampf(0.5f + (y - l[i]) * nl[i], 0, 1);
            float cov = fmaxf(cu, cl) * clampf(1.5f - sd_ell(&ke, x, y), 0, 1);
            if (cov > 0.004f)
                plot(f, x, y, c, cov);
        }
    }
}

void r_tri_init(tri_t *t, float r) {
    float o = (t->v[2] - t->v[0]) * (t->v[5] - t->v[1]) - (t->v[3] - t->v[1]) * (t->v[4] - t->v[0]);
    for (int i = 0; i < 3; i++) {
        float ax = t->v[2 * i], ay = t->v[2 * i + 1], bx = t->v[(2 * i + 2) % 6], by = t->v[(2 * i + 3) % 6];
        float ex = bx - ax, ey = by - ay, l = sqrtf(ex * ex + ey * ey), s = o > 0 ? 1 : -1;
        t->n[i][0] = -ey / l * s;
        t->n[i][1] = ex / l * s;
        t->n[i][2] = -(t->n[i][0] * ax + t->n[i][1] * ay);
        t->u[i][0] = ex / l;
        t->u[i][1] = ey / l;
        t->len[i] = l;
    }
    t->r = r;
}

static inline float tri_out(const tri_t *t, float x, float y) {
    float best = INFINITY;
    for (int i = 0; i < 3; i++) {
        float d = t->n[i][0] * x + t->n[i][1] * y + t->n[i][2];
        if (d >= 0)
            continue;
        float rx = x - t->v[2 * i], ry = y - t->v[2 * i + 1], s = rx * t->u[i][0] + ry * t->u[i][1];
        float cand;
        if (s < 0) {
            cand = sqrtf(rx * rx + ry * ry);
        } else if (s > t->len[i]) {
            float qx = x - t->v[(2 * i + 2) % 6], qy = y - t->v[(2 * i + 3) % 6];
            cand = sqrtf(qx * qx + qy * qy);
        } else {
            cand = -d;
        }
        best = fminf(best, cand);
    }
    return best == INFINITY ? 0 : best;
}

static bool tri_span(const tri_t *t, float y, float k, float *lo, float *hi) {
    *lo = -INFINITY;
    *hi = INFINITY;
    for (int i = 0; i < 3; i++) {
        float nx = t->n[i][0], rest = k - t->n[i][1] * y - t->n[i][2];
        if (nx > 1e-6f)
            *lo = fmaxf(*lo, rest / nx);
        else if (nx < -1e-6f)
            *hi = fminf(*hi, rest / nx);
        else if (rest > 0)
            return false;
    }
    return *lo <= *hi;
}

void r_triangle(uint16_t *f, const tri_t *t, const ell_t *occ, uint16_t c) {
    float y0f = fminf(fminf(t->v[1], t->v[3]), t->v[5]) - t->r, y1f = fmaxf(fmaxf(t->v[1], t->v[3]), t->v[5]) + t->r;
    int y0 = fmaxf(floorf(y0f) - 1, 0), y1 = fminf(ceilf(y1f) + 1, LCD_H - 1);
    for (int y = y0; y <= y1; y++) {
        float olo, ohi, ilo, ihi;
        if (!tri_span(t, y, -t->r - 0.5f, &olo, &ohi))
            continue;
        int x0 = fmaxf(ceilf(olo), 0), x1 = fminf(floorf(ohi), LCD_W - 1);
        int sa = x1 + 1, sb = x1;
        if (tri_span(t, y, 0, &ilo, &ihi)) {
            sa = fmaxf(ceilf(ilo), x0);
            sb = fminf(floorf(ihi), x1);
        }
        int qa = x1 + 1, qb = x1;
        float qlo, qhi;
        if (occ && ell_span(y, occ, -2, &qlo, &qhi)) {
            qa = ceilf(qlo);
            qb = floorf(qhi);
        }
        for (int x = x0; x <= x1; x++) {
            if (x >= qa && x <= qb) {
                x = qb;
                continue;
            }
            if (x >= sa && x <= sb) {
                int e = qa > x && qa <= sb ? qa - 1 : sb;
                run(f, y, x, e, c, 1);
                x = e;
                continue;
            }
            float cov = 0.5f - (tri_out(t, x, y) - t->r);
            if (cov > 0)
                plot(f, x, y, c, fminf(cov, 1));
        }
    }
}

static inline float sd_seg(float px, float py, float ax, float ay, float bx, float by) {
    float pax = px - ax, pay = py - ay, bax = bx - ax, bay = by - ay;
    float h = clampf((pax * bax + pay * bay) / (bax * bax + bay * bay + 1e-9f), 0, 1);
    float dx = pax - bax * h, dy = pay - bay * h;
    return sqrtf(dx * dx + dy * dy);
}

void r_stroke(uint16_t *f, const poly_t *l, uint16_t c, float alpha) {
    const float R = l->hw + 1;
    float ymin = INFINITY, ymax = -INFINITY;
    for (int i = 0; i < l->n; i++) {
        ymin = fminf(ymin, l->p[i][1]);
        ymax = fmaxf(ymax, l->p[i][1]);
    }
    int y0 = fmaxf(floorf(ymin - R), 0), y1 = fminf(ceilf(ymax + R), LCD_H - 1);
    for (int y = y0; y <= y1; y++) {
        float lo = INFINITY, hi = -INFINITY;
        for (int i = 0; i + 1 < l->n; i++) {
            float ax = l->p[i][0], ay = l->p[i][1], bx = l->p[i + 1][0], by = l->p[i + 1][1];
            if (y < fminf(ay, by) - R || y > fmaxf(ay, by) + R)
                continue;
            float xl = fminf(ax, bx) - R, xh = fmaxf(ax, bx) + R, dy = by - ay;
            if (fabsf(dy) > 1e-3f) {
                float dx = bx - ax, xc = ax + (y - ay) * dx / dy, half = R * sqrtf(dx * dx + dy * dy) / fabsf(dy);
                xl = fmaxf(xl, xc - half);
                xh = fminf(xh, xc + half);
            }
            lo = fminf(lo, xl);
            hi = fmaxf(hi, xh);
        }
        int x0 = fmaxf(ceilf(lo), 0), x1 = fminf(floorf(hi), LCD_W - 1);
        for (int x = x0; x <= x1; x++) {
            float d = INFINITY;
            for (int i = 0; i + 1 < l->n; i++)
                d = fminf(d, sd_seg(x, y, l->p[i][0], l->p[i][1], l->p[i + 1][0], l->p[i + 1][1]));
            float cov = 0.5f - (d - l->hw);
            if (cov > 0)
                plot(f, x, y, c, fminf(cov, 1) * alpha);
        }
    }
}

void r_rect(uint16_t *f, int x0, int y0, int x1, int y1, uint16_t c) {
    x0 = x0 < 0 ? 0 : x0, y0 = y0 < 0 ? 0 : y0;
    x1 = x1 > LCD_W ? LCD_W : x1, y1 = y1 > LCD_H ? LCD_H : y1;
    for (int x = x0; x < x1; x++)
        for (int y = y0; y < y1; y++)
            *px(f, x, y) = c;
}

int r_text(uint16_t *f, int x, int y, const char *s, int n, int k, int cx0, int cx1, uint16_t c) {
    for (int i = 0; i < n; i++, x += FONT_W * k) {
        uint8_t ch = s[i];
        int g = ch == 1 ? FONT_ELLIPSIS : ch >= 32 && ch < 127 ? ch - 32 : '?' - 32;
        if (x >= cx1)
            break;
        if (x + FONT_W * k <= cx0)
            continue;
        for (int r = 0; r < FONT_H; r++) {
            uint8_t bits = font_6x13[g][r];
            for (int b = 0; bits && b < FONT_W; b++)
                if (bits >> (FONT_W - 1 - b) & 1)
                    for (int dx = 0; dx < k; dx++) {
                        int xx = x + b * k + dx;
                        if (xx < cx0 || xx >= cx1 || xx >= LCD_W)
                            continue;
                        for (int dy = 0; dy < k; dy++) {
                            int yy = y + r * k + dy;
                            if (yy >= 0 && yy < LCD_H)
                                *px(f, xx, yy) = c;
                        }
                    }
        }
    }
    return x;
}
