#include <math.h>

#include "cat.h"
#include "render.h"

#define RGB(h) (uint16_t)((((h) >> 19 & 0x1F) << 11) | (((h) >> 10 & 0x3F) << 5) | ((h) >> 3 & 0x1F))

#define C_BASE RGB(0x1e1e2e)
#define C_MANTLE RGB(0x181825)
#define C_CRUST RGB(0x11111b)
#define C_SURF0 RGB(0x313244)
#define C_SURF1 RGB(0x45475a)
#define C_LASH RGB(0x585b70)
#define C_LINE RGB(0x7f849c)
#define C_TOE RGB(0x9399b2)
#define C_RIM RGB(0xa6adc8)
#define C_FUR RGB(0xcdd6f4)
#define C_PINK RGB(0xf5c2e7)
#define C_MAUVE RGB(0xcba6f7)
#define C_RED RGB(0xf38ba8)
#define C_PEACH RGB(0xfab387)
#define C_YELLOW RGB(0xf9e2af)
#define C_GREEN RGB(0xa6e3a1)
#define C_SKY RGB(0x89dceb)
#define C_BLUE RGB(0x89b4fa)
#define C_LAVENDER RGB(0xb4befe)

#define PI 3.1415926f

static const pose_t *P;
static float ct, st;

static inline float clampf(float v, float a, float b) { return v < a ? a : v > b ? b : v; }

static void at(float lx, float ly, float *x, float *y) {
    float a = lx * P->sx, b = ly * P->sy;
    *x = P->hx + P->face + a * ct - b * st;
    *y = P->hy + a * st + b * ct;
}

static void dot(uint16_t *f, float x, float y, float r, uint16_t c, float alpha) {
    if (alpha <= 0.01f)
        return;
    ell_t e = {x, y, r, r};
    r_ellipse(f, &e, NULL, c, alpha);
}

static void line(uint16_t *f, float x0, float y0, float x1, float y1, float hw, uint16_t c, float alpha) {
    poly_t l = {.n = 2, .hw = hw};
    l.p[0][0] = x0, l.p[0][1] = y0, l.p[1][0] = x1, l.p[1][1] = y1;
    r_stroke(f, &l, c, alpha);
}

static void ears(uint16_t *f, const ell_t *head) {
    static const float ear[3][2] = {{-60, -24}, {-14, -50}, {-48, -82}};
    for (int i = 0; i < 2; i++) {
        float sg = i ? 1 : -1, a = P->ear[i], ca = cosf(a), sa = sinf(a), shrink = 1 - 0.25f * P->ear_flat;
        float px = -sg * (ear[0][0] + ear[1][0]) / 2, py = (ear[0][1] + ear[1][1]) / 2;
        float pts[3][2], gx = 0, gy = 0;
        for (int k = 0; k < 3; k++) {
            float dx = -sg * ear[k][0] - px, dy = (ear[k][1] - py) * (k == 2 ? shrink : 1);
            pts[k][0] = px + ca * dx - sa * dy;
            pts[k][1] = py + sa * dx + ca * dy;
            gx += pts[k][0] / 3;
            gy += pts[k][1] / 3;
        }
        tri_t outer, inner;
        for (int k = 0; k < 3; k++) {
            float ox, oy, ix, iy;
            at(pts[k][0] - P->face / P->sx * 0.7f, pts[k][1], &ox, &oy);
            at(gx + (pts[k][0] - gx) * 0.55f - P->face / P->sx * 0.7f, gy + 3 + (pts[k][1] - gy) * 0.55f, &ix, &iy);
            outer.v[2 * k] = ox, outer.v[2 * k + 1] = oy;
            inner.v[2 * k] = ix, inner.v[2 * k + 1] = iy;
        }
        r_tri_init(&outer, 5);
        r_tri_init(&inner, 3);
        r_triangle(f, &outer, head, C_FUR);
        r_triangle(f, &inner, head, C_PINK);
    }
}

static void eyes(uint16_t *f) {
    float lv = clampf(fmaxf(P->lid, P->happy), 0, 1);
    for (int i = 0; i < 2; i++) {
        float sg = i ? 1 : -1, ex, ey, erx = 9.5f * P->sx, ery = 11.5f * P->sy;
        at(sg * 24, -4, &ex, &ey);
        ell_t eye = {ex, ey, erx, ery};
        if (lv < 0.99f) {
            r_ellipse(f, &eye, NULL, C_GREEN, 1);
            float pw = clampf(3.4f * P->pupil_w, 1.6f, 8.5f);
            ell_t pupil = {ex + P->gaze_x * 2.8f, ey + 0.5f + P->gaze_y * 2, pw, 8 * P->sy};
            r_ellipse(f, &pupil, &eye, C_CRUST, 1);
            ell_t shine = {ex - 2.8f + P->gaze_x * 1.2f, ey - 4.5f + P->gaze_y, 2.3f, 2.3f};
            r_ellipse(f, &shine, &eye, C_FUR, 1);
        }
        if (lv > 0.01f)
            r_ell_fill(f, &eye, 0.9f, NULL, ey - ery - 1 + lv * (2 * ery + 2), C_FUR, 1);
        if (P->happy > 0.05f) {
            poly_t arc = {.n = 9, .hw = 1.3f};
            for (int k = 0; k < 9; k++) {
                float u = (k - 4) / 4.f;
                arc.p[k][0] = ex + u * 8 * P->sx;
                arc.p[k][1] = ey + 3 - 6 * (1 - u * u);
            }
            r_stroke(f, &arc, C_SURF1, P->happy);
        } else if (lv > 0.7f) {
            poly_t lash = {.n = 9, .hw = 0.8f};
            for (int k = 0; k < 9; k++) {
                float u = (k - 4) / 4.f;
                lash.p[k][0] = ex + u * 8 * P->sx;
                lash.p[k][1] = P->yawn > 0.4f ? ey + 1 - 4 * (1 - fabsf(u)) : ey + 2 + 2.5f * (1 - u * u);
            }
            r_stroke(f, &lash, C_LASH, (lv - 0.7f) / 0.3f);
        }
    }
}

static void mouth(uint16_t *f) {
    float nx0, ny0, nx1, ny1, nx2, ny2;
    at(-4.5f, 6.5f, &nx0, &ny0);
    at(4.5f, 6.5f, &nx1, &ny1);
    at(0, 11, &nx2, &ny2);
    tri_t nose = {{nx0, ny0, nx1, ny1, nx2, ny2}};
    r_tri_init(&nose, 1.4f);
    r_triangle(f, &nose, NULL, C_RED);

    float m = fmaxf(P->yawn, P->pant);
    float ma = clampf(1 - m * 4, 0, 1);
    if (ma > 0)
        for (int i = 0; i < 2; i++) {
            float sg = i ? 1 : -1;
            poly_t arc = {.n = 7, .hw = 0.65f};
            for (int k = 0; k < 7; k++) {
                float a = k * PI / 6;
                at(sg * 3.2f + 3.2f * cosf(a), 12 + 3.2f * sinf(a), &arc.p[k][0], &arc.p[k][1]);
            }
            r_stroke(f, &arc, C_LINE, ma);
        }
    if (m > 0.02f) {
        float mx, my;
        at(0, 17 + 2 * m, &mx, &my);
        ell_t mo = {mx, my, 6.5f * m * P->sx, 8.5f * m * P->sy};
        r_ellipse(f, &mo, NULL, C_MANTLE, 1);
        float tl = P->pant > P->yawn ? 1.6f : 1;
        ell_t tongue = {mx, my + 4.5f * m * P->sy * tl, 4.2f * fmaxf(m, 0.5f), 3.6f * fmaxf(m, 0.5f) * tl};
        r_ellipse(f, &tongue, P->pant > P->yawn ? NULL : &mo, C_PINK, 1);
    }
}

static void whiskers(uint16_t *f) {
    for (int i = 0; i < 2; i++) {
        float sg = i ? 1 : -1;
        for (int k = 0; k < 2; k++) {
            float a = (k ? 0.06f : -0.16f) - P->whisker + sg * P->tilt;
            float x0, y0;
            at(sg * 30, 8 + k * 5, &x0, &y0);
            line(f, x0, y0, x0 + sg * cosf(a) * 28, y0 + sinf(a) * 28, 0.6f, C_LINE, 1);
        }
    }
}

static void paws(uint16_t *f) {
    for (int i = 0; i < 2; i++) {
        float sg = i ? 1 : -1, a = P->arm[i];
        float ux, uy;
        at(sg * 50, -30, &ux, &uy);
        float pcx = P->paw_x[i] + (ux - P->paw_x[i]) * a, pcy = P->paw_y[i] + (uy - P->paw_y[i]) * a;
        if (a > 0.02f) {
            float bx = P->paw_x[i] + sg * 4, by = LCD_H + 12;
            line(f, bx, by, pcx, pcy, 13.2f, C_RIM, 1);
            line(f, bx, by, pcx, pcy, 12, C_FUR, 1);
        }
        ell_t rim = {pcx, pcy, 15.2f, 12.2f}, paw = {pcx, pcy, 14, 11};
        r_ellipse(f, &rim, NULL, C_RIM, 1);
        r_ellipse(f, &paw, NULL, C_FUR, 1);
        for (int k = -1; k <= 1; k += 2)
            line(f, pcx + k * 4, pcy - 8, pcx + k * 4, pcy - 3.5f, 0.55f, C_TOE, 1);
    }
}

static void zee(uint16_t *f, float x, float y, float s, float alpha) {
    poly_t z = {.n = 4, .hw = 0.8f + 0.25f * s};
    float w = 5 * s, h = 5 * s;
    z.p[0][0] = x - w, z.p[0][1] = y - h;
    z.p[1][0] = x + w, z.p[1][1] = y - h;
    z.p[2][0] = x - w, z.p[2][1] = y + h;
    z.p[3][0] = x + w, z.p[3][1] = y + h;
    r_stroke(f, &z, C_LAVENDER, alpha);
}

static void note(uint16_t *f, float x, float y, float s, float alpha) {
    ell_t head = {x, y, 3.4f * s, 2.6f * s};
    r_ellipse(f, &head, NULL, C_MAUVE, alpha);
    line(f, x + 3 * s, y - 0.5f, x + 3 * s, y - 12 * s, 0.7f, C_MAUVE, alpha);
    line(f, x + 3 * s, y - 12 * s, x + 7 * s, y - 8 * s, 0.7f, C_MAUVE, alpha);
}

static void overlays(uint16_t *f) {
    for (int i = 0; i < NPART; i++) {
        const part_t *n = &P->notes[i];
        if (n->life <= 0)
            continue;
        float k = n->age / n->life, a = k < 0.15f ? k / 0.15f : 1 - (k - 0.15f) / 0.85f;
        note(f, n->x + 6 * sinf(n->age * 3), n->y - 34 * k, n->size, a);
    }
    for (int i = 0; i < NPART; i++) {
        const part_t *z = &P->z[i];
        if (z->life <= 0)
            continue;
        float k = z->age / z->life, a = k < 0.2f ? k / 0.2f : 1 - (k - 0.2f) / 0.8f;
        zee(f, z->x + 22 * k + 3 * sinf(z->age * 2.5f), z->y - 30 * k, 0.6f + 0.6f * k, a);
    }

    if (P->meter > 0.01f) {
        float v = clampf(P->meter_v, 0, 1.5f), w = 76, x0 = 120 - w / 2, y = 9;
        line(f, x0, y, x0 + w * fmaxf(v, 1), y, 3, C_SURF0, P->meter);
        if (v > 0.005f)
            line(f, x0, y, x0 + w * fminf(v, 1), y, 3, C_LAVENDER, P->meter);
        if (v > 1.005f)
            line(f, x0 + w, y, x0 + w * v, y, 3, C_PEACH, P->meter);
    }

    dot(f, 225, 12, 4, C_BLUE, P->dot);
    dot(f, 14, 12, 3.5f, C_PEACH, P->mic);
    dot(f, P->mic > 0.01f ? 26 : 14, 12, 3.5f, C_RED, P->cam);

    if (P->bolt > 0.01f) {
        poly_t b = {.n = 4, .hw = 1.4f};
        float x = 205, y = 30;
        b.p[0][0] = x + 3, b.p[0][1] = y - 9;
        b.p[1][0] = x - 3, b.p[1][1] = y + 1;
        b.p[2][0] = x + 3, b.p[2][1] = y - 1;
        b.p[3][0] = x - 3, b.p[3][1] = y + 9;
        r_stroke(f, &b, C_YELLOW, P->bolt);
    }

    if (P->unplug > 0.01f) {
        poly_t b = {.n = 4, .hw = 1.4f};
        float x = 205 + 2 * P->unplug_k, y = 30 + 14 * P->unplug_k * P->unplug_k;
        b.p[0][0] = x + 3, b.p[0][1] = y - 9;
        b.p[1][0] = x - 3, b.p[1][1] = y + 1;
        b.p[2][0] = x + 3, b.p[2][1] = y - 1;
        b.p[3][0] = x - 3, b.p[3][1] = y + 9;
        r_stroke(f, &b, C_LINE, P->unplug);
    }

    if (P->question > 0.01f) {
        poly_t q = {.n = 8, .hw = 1.4f};
        float x = 186, y = 26;
        for (int k = 0; k < 7; k++) {
            float a = PI + k * (PI * 1.25f) / 6;
            q.p[k][0] = x + 5 * cosf(a), q.p[k][1] = y - 4 + 5 * sinf(a);
        }
        q.p[7][0] = x, q.p[7][1] = y + 5;
        r_stroke(f, &q, C_YELLOW, P->question);
        dot(f, x, y + 10, 1.6f, C_YELLOW, P->question);
    }

    if (P->sweat >= 0) {
        float k = P->sweat / 1.6f, sx, sy;
        at(52, -26 + 22 * k, &sx, &sy);
        float a = k < 0.15f ? k / 0.15f : k > 0.8f ? (1 - k) / 0.2f : 1;
        tri_t tip = {{sx - 2.6f, sy, sx + 2.6f, sy, sx, sy - 6}};
        r_tri_init(&tip, 0.4f);
        dot(f, sx, sy + 0.5f, 3, C_SKY, a);
        if (a > 0.5f)
            r_triangle(f, &tip, NULL, C_SKY);
    }
}

void draw_cat(uint16_t *f, const pose_t *p) {
    P = p;
    ct = cosf(p->tilt);
    st = sinf(p->tilt);
    r_clear(f, C_BASE);

    ell_t head = {p->hx, p->hy, 64 * p->sx, 52 * p->sy};
    ears(f, &head);
    r_ellipse(f, &head, NULL, C_FUR, 1);
    for (int i = 0; i < 2; i++) {
        float bx, by;
        at((i ? 1 : -1) * 38, 10, &bx, &by);
        ell_t blush = {bx, by, 8 * p->sx, 4.5f * p->sy};
        r_ellipse(f, &blush, NULL, C_PINK, p->blush);
    }
    eyes(f);
    mouth(f);
    whiskers(f);
    paws(f);
    overlays(f);
}
