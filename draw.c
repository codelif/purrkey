#include <math.h>
#include <stdlib.h>

#include "cat.h"
#include "proto.h"
#include "render.h"
#include "theme.h"
#include "totp.h"
#include "crypto.h"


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
    for (int i = 0; i < 2; i++) {
        float sg = i ? 1 : -1, out = sg * P->ear[i], th = 0.52f + 1.05f * out;
        float fl = P->ear_flat, len = 54 * (1 - 0.4f * fl), shift = -P->face / P->sx * 0.7f;
        float b[2][2], phi[2] = {1.22f + 0.22f * out, 0.18f + 0.7f * out}, ri[2] = {0.86f, 0.86f};
        for (int k = 0; k < 2; k++) {
            b[k][0] = sg * 64 * ri[k] * sinf(phi[k]) + shift;
            b[k][1] = -52 * ri[k] * cosf(phi[k]);
        }
        float mx = (b[0][0] + b[1][0]) / 2, my = (b[0][1] + b[1][1]) / 2, tx = mx + sg * len * sinf(th), ty = my - len * cosf(th);
        float lo[3][2] = {{b[0][0], b[0][1]}, {b[1][0], b[1][1]}, {tx, ty}}, li[3][2];
        for (int k = 0; k < 2; k++) {
            float w = k ? 0.35f + 0.25f * fl : 0.35f;
            li[k][0] = b[k][0] + (mx - b[k][0]) * w;
            li[k][1] = b[k][1] + (my - b[k][1]) * w;
        }
        li[2][0] = mx + (tx - mx) * (0.74f - 0.22f * fl);
        li[2][1] = my + (ty - my) * (0.74f - 0.22f * fl);
        tri_t outer, inner;
        for (int k = 0; k < 3; k++) {
            at(lo[k][0], lo[k][1], &outer.v[2 * k], &outer.v[2 * k + 1]);
            at(li[k][0], li[k][1], &inner.v[2 * k], &inner.v[2 * k + 1]);
        }
        r_tri_init(&outer, 5);
        r_tri_init(&inner, 3);
        r_triangle(f, &outer, head, pal[K_EAR]);
        r_triangle(f, &inner, head, pal[K_INNER]);
    }
}

typedef struct {
    float ex, ey, erx, ery, w, c0, c1, pt, lv, ll;
} lid_t;

static void lid_at(const lid_t *L, float dx, float *u, float *l) {
    float t = dx / L->erx, s = t * t < 1 ? sqrtf(1 - t * t) : 0, top = L->ey - L->ery * s, bot = L->ey + L->ery * s;
    float a = fminf(fabsf(dx / L->w), 1.2f), sh = a * a + (a - a * a) * L->pt;
    float c = clampf(L->ey + (L->c1 + (L->c0 - L->c1) * (1 - sh)) * P->sy, top, bot);
    *u = top + (c - top) * L->lv;
    *l = bot + (c - bot) * L->ll;
}

static void eyes(uint16_t *f) {
    float lv = clampf(fmaxf(P->lid, P->happy), 0, 1);
    float mh = lv > 0.001f ? clampf(P->happy / lv, 0, 1) : 0, my = clampf((P->yawn - 0.4f) / 0.3f, 0, 1) * (1 - mh);
    lid_t L = { .lv = lv, .ll = lv * lv + (lv - lv * lv) * mh, .pt = my};
    L.c0 = 4.5f - 7.5f * fmaxf(mh, my);
    L.c1 = 2 + mh - my;
    uint16_t lash = r_mix(pal[K_LASH], pal[K_ARC], mh);
    for (int i = 0; i < 2; i++) {
        float sg = i ? 1 : -1, ex, ey, erx = 9.5f * P->sx, ery = 11.5f * P->sy;
        at(sg * 24, -4, &ex, &ey);
        L.ex = ex, L.ey = ey, L.erx = erx, L.ery = ery, L.w = erx - 0.6f;
        ell_t eye = {ex, ey, erx, ery};
        if (lv < 0.995f) {
            r_ellipse(f, &eye, NULL, pal[K_EYE], 1);
            float pw = clampf(3.4f * P->pupil_w, 1.6f, 8.5f);
            ell_t pupil = {ex + P->gaze_x * 2.8f, ey + 0.5f + P->gaze_y * 2, pw, 8 * P->sy};
            r_ellipse(f, &pupil, &eye, pal[K_PUPIL], 1);
            ell_t shine = {ex - 2.8f + P->gaze_x * 1.2f, ey - 4.5f + P->gaze_y, 2.3f, 2.3f};
            r_ellipse(f, &shine, &eye, pal[K_SHINE], 1);
            if (lv > 0.002f) {
                float us[32], ls[32];
                int x0 = floorf(ex - erx - 2), n = fminf(ceilf(ex + erx + 2) - x0 + 1, 32);
                for (int k = 0; k < n; k++)
                    lid_at(&L, x0 + k - ex, &us[k], &ls[k]);
                r_lids(f, &eye, x0, n, us, ls, pal[K_FUR]);
            }
        }
        float a = clampf(lv / 0.3f, 0, 1);
        if (a > 0.01f) {
            poly_t ln = {.n = 11, .hw = 0.8f + 0.5f * mh};
            float xe = L.w;
            for (int k = 0; k < 11; k++) {
                float dx = (k - 5) / 5.f * xe, l;
                ln.p[k][0] = ex + dx;
                lid_at(&L, dx, &ln.p[k][1], &l);
            }
            r_stroke(f, &ln, lash, a * a * (3 - 2 * a));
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
    r_triangle(f, &nose, NULL, pal[K_NOSE]);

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
            r_stroke(f, &arc, pal[K_LINE], ma);
        }
    if (m > 0.02f) {
        float mx, my;
        at(0, 17 + 2 * m, &mx, &my);
        ell_t mo = {mx, my, 6.5f * m * P->sx, 8.5f * m * P->sy};
        r_ellipse(f, &mo, NULL, pal[K_MOUTH], 1);
        float tl = P->pant > P->yawn ? 1.6f : 1;
        ell_t tongue = {mx, my + 4.5f * m * P->sy * tl, 4.2f * fmaxf(m, 0.5f), 3.6f * fmaxf(m, 0.5f) * tl};
        r_ellipse(f, &tongue, P->pant > P->yawn ? NULL : &mo, pal[K_INNER], 1);
    }
}

static void whiskers(uint16_t *f) {
    for (int i = 0; i < 2; i++) {
        float sg = i ? 1 : -1;
        for (int k = 0; k < 2; k++) {
            float a = (k ? 0.06f : -0.16f) - P->whisker + sg * P->tilt;
            float x0, y0;
            at(sg * 30, 8 + k * 5, &x0, &y0);
            line(f, x0, y0, x0 + sg * cosf(a) * 28, y0 + sinf(a) * 28, 0.6f, pal[K_WHISK], 1);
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
            line(f, bx, by, pcx, pcy, 13.2f, pal[K_RIM], 1);
            line(f, bx, by, pcx, pcy, 12, pal[K_PAW], 1);
        }
        ell_t rim = {pcx, pcy, 15.2f, 12.2f}, paw = {pcx, pcy, 14, 11};
        r_ellipse(f, &rim, NULL, pal[K_RIM], 1);
        r_ellipse(f, &paw, NULL, pal[K_PAW], 1);
        for (int k = -1; k <= 1; k += 2)
            line(f, pcx + k * 4, pcy - 8, pcx + k * 4, pcy - 3.5f, 0.55f, pal[K_TOE], 1);
    }
}

static void zee(uint16_t *f, float x, float y, float s, float alpha) {
    poly_t z = {.n = 4, .hw = 0.8f + 0.25f * s};
    float w = 5 * s, h = 5 * s;
    z.p[0][0] = x - w, z.p[0][1] = y - h;
    z.p[1][0] = x + w, z.p[1][1] = y - h;
    z.p[2][0] = x - w, z.p[2][1] = y + h;
    z.p[3][0] = x + w, z.p[3][1] = y + h;
    r_stroke(f, &z, pal[K_ZZZ], alpha);
}

static void note(uint16_t *f, float x, float y, float s, float alpha) {
    ell_t head = {x, y, 3.4f * s, 2.6f * s};
    r_ellipse(f, &head, NULL, pal[K_NOTE], alpha);
    line(f, x + 3 * s, y - 0.5f, x + 3 * s, y - 12 * s, 0.7f, pal[K_NOTE], alpha);
    line(f, x + 3 * s, y - 12 * s, x + 7 * s, y - 8 * s, 0.7f, pal[K_NOTE], alpha);
}

static void key_icon(uint16_t *f, float x, float y, uint16_t c, float a) {
    float ca = cosf(-0.6f), sa = sinf(-0.6f);
#define R(lx, ly, ox, oy) (ox = x + (lx) * ca - (ly) * sa, oy = y + (lx) * sa + (ly) * ca)
    poly_t ring = {.n = 12, .hw = 1.4f};
    for (int k = 0; k < 12; k++) {
        float u = k * 2 * PI / 11;
        R(-6 + 4.2f * cosf(u), 4.2f * sinf(u), ring.p[k][0], ring.p[k][1]);
    }
    r_stroke(f, &ring, c, a);
    poly_t shaft = {.n = 2, .hw = 1.4f};
    R(-1.8f, 0, shaft.p[0][0], shaft.p[0][1]);
    R(10, 0, shaft.p[1][0], shaft.p[1][1]);
    r_stroke(f, &shaft, c, a);
    for (int k = 0; k < 2; k++) {
        poly_t tooth = {.n = 2, .hw = 1.2f};
        R(5.5f + k * 3.5f, 0, tooth.p[0][0], tooth.p[0][1]);
        R(5.5f + k * 3.5f, 3.6f - k, tooth.p[1][0], tooth.p[1][1]);
        r_stroke(f, &tooth, c, a);
    }
#undef R
}

static void warn_icon(uint16_t *f, float x, float y, uint16_t c, float a) {
    poly_t t = {.n = 4, .hw = 1.4f};
    float v[4][2] = {{0, -9}, {9, 7}, {-9, 7}, {0, -9}};
    for (int k = 0; k < 4; k++)
        t.p[k][0] = x + v[k][0], t.p[k][1] = y + v[k][1];
    r_stroke(f, &t, c, a);
    line(f, x, y - 3, x, y + 1.5f, 1.3f, c, a);
    dot(f, x, y + 4.4f, 1.3f, c, a);
}

static void export_icon(uint16_t *f, float x, float y, uint16_t c, float a) {
    poly_t b = {.n = 4, .hw = 1.4f};
    float v[4][2] = {{-8, -1}, {-8, 8}, {8, 8}, {8, -1}};
    for (int k = 0; k < 4; k++)
        b.p[k][0] = x + v[k][0], b.p[k][1] = y + v[k][1];
    r_stroke(f, &b, c, a);
    line(f, x, y + 3, x, y - 9, 1.4f, c, a);
    poly_t h = {.n = 3, .hw = 1.4f};
    h.p[0][0] = x - 4, h.p[0][1] = y - 5;
    h.p[1][0] = x, h.p[1][1] = y - 9;
    h.p[2][0] = x + 4, h.p[2][1] = y - 5;
    r_stroke(f, &h, c, a);
}

static void import_icon(uint16_t *f, float x, float y, uint16_t c, float a) {
    poly_t b = {.n = 4, .hw = 1.4f};
    float v[4][2] = {{-8, -1}, {-8, 8}, {8, 8}, {8, -1}};
    for (int k = 0; k < 4; k++)
        b.p[k][0] = x + v[k][0], b.p[k][1] = y + v[k][1];
    r_stroke(f, &b, c, a);
    line(f, x, y - 9, x, y + 3, 1.4f, c, a);
    poly_t h = {.n = 3, .hw = 1.4f};
    h.p[0][0] = x - 4, h.p[0][1] = y - 1;
    h.p[1][0] = x, h.p[1][1] = y + 3;
    h.p[2][0] = x + 4, h.p[2][1] = y - 1;
    r_stroke(f, &h, c, a);
}

static void trash_icon(uint16_t *f, float x, float y, uint16_t c, float a) {
    line(f, x - 8, y - 6, x + 8, y - 6, 1.4f, c, a);
    poly_t hd = {.n = 4, .hw = 1.1f};
    float hv[4][2] = {{-3, -6}, {-3, -9}, {3, -9}, {3, -6}};
    for (int k = 0; k < 4; k++)
        hd.p[k][0] = x + hv[k][0], hd.p[k][1] = y + hv[k][1];
    r_stroke(f, &hd, c, a);
    poly_t can = {.n = 4, .hw = 1.4f};
    float cv[4][2] = {{-6, -6}, {-5, 9}, {5, 9}, {6, -6}};
    for (int k = 0; k < 4; k++)
        can.p[k][0] = x + cv[k][0], can.p[k][1] = y + cv[k][1];
    r_stroke(f, &can, c, a);
    line(f, x - 2, y - 2, x - 2, y + 5.5f, 1, c, a);
    line(f, x + 2, y - 2, x + 2, y + 5.5f, 1, c, a);
}

static void clock_icon(uint16_t *f, float x, float y, uint16_t c, float a) {
    poly_t ring = {.n = 12, .hw = 1.4f};
    for (int k = 0; k < 12; k++) {
        float u = k * 2 * PI / 11;
        ring.p[k][0] = x + 9 * cosf(u), ring.p[k][1] = y + 9 * sinf(u);
    }
    r_stroke(f, &ring, c, a);
    poly_t h = {.n = 3, .hw = 1.3f};
    h.p[0][0] = x, h.p[0][1] = y - 5.5f;
    h.p[1][0] = x, h.p[1][1] = y;
    h.p[2][0] = x + 4, h.p[2][1] = y + 2.5f;
    r_stroke(f, &h, c, a);
}

static void pen_icon(uint16_t *f, float x, float y, uint16_t c, float a) {
    line(f, x + 7, y - 9, x - 1, y - 1, 2.4f, c, a);
    tri_t nib = {{x - 2.8f, y - 2.6f, x + 0.6f, y + 0.8f, x - 4.6f, y + 2.6f}};
    r_tri_init(&nib, 0.5f);
    r_triangle(f, &nib, NULL, c);
    poly_t sq = {.n = 9, .hw = 0.8f};
    for (int k = 0; k < 9; k++) {
        float u = k / 8.f;
        sq.p[k][0] = x - 9 + 18 * u;
        sq.p[k][1] = y + 7 + 1.8f * sinf(u * 3 * PI);
    }
    r_stroke(f, &sq, c, a * 0.8f);
}

static int lum(uint16_t c) { return ((c >> 11) & 31) * 2 * 299 + ((c >> 5) & 63) * 587 + (c & 31) * 2 * 114; }

static void rrect(uint16_t *f, int x0, int y0, int x1, int y1, int r, uint16_t c) {
    r_rect(f, x0 + r, y0, x1 - r, y1, c);
    r_rect(f, x0, y0 + r, x1, y1 - r, c);
    for (int i = 0; i < 4; i++) {
        ell_t e = {(i & 1 ? x1 - r : x0 + r) - .5f, (i >> 1 ? y1 - r : y0 + r) - .5f, r, r};
        r_ellipse(f, &e, NULL, c, 1);
    }
}

static void pie(uint16_t *f, float cx, float cy, float r, float left, uint16_t face, uint16_t fill, uint16_t rim) {
    ell_t o = {cx, cy, r + 1.2f, r + 1.2f}, i = {cx, cy, r, r};
    r_ellipse(f, &o, NULL, rim, 1);
    r_ellipse(f, &i, NULL, face, 1);
    float from = (1 - left) * 2 * PI, rr = (r - 1.5f) * (r - 1.5f);
    for (int y = cy - r; y <= cy + r; y++)
        for (int x = cx - r; x <= cx + r; x++) {
            float dx = x + .5f - cx, dy = y + .5f - cy, a = atan2f(dx, -dy);
            if (dx * dx + dy * dy <= rr && (a < 0 ? a + 2 * PI : a) >= from)
                r_rect(f, x, y, x + 1, y + 1, fill);
        }
}

static void sign(uint16_t *f) {
    totp_rec_t r;
    if (P->sign < 0.01f || P->sign_y >= LCD_H || !totp_get(P->sign_idx, &r))
        return;
    int digits = r.digits >= 6 && r.digits <= 8 ? r.digits : 6, half = digits / 2;
    uint32_t code = totp_code(&r, P->sign_ms, NULL);
    cr_wipe(&r, sizeof r);
    char d[9];
    for (int i = digits; i >= 0; i--)
        if (i == half)
            d[i] = ' ';
        else
            d[i] = '0' + code % 10, code /= 10;
    code = 0;
    static const int keys[] = {K_BG, K_MOUTH, K_PUPIL, K_SHINE};
    uint16_t card = pal[K_YELLOW], ink = pal[K_BG];
    int bd = -1;
    for (unsigned i = 0; i < sizeof keys / sizeof *keys; i++) {
        int dl = abs(lum(pal[keys[i]]) - lum(card));
        if (dl > bd)
            bd = dl, ink = pal[keys[i]];
    }
    int y0 = P->sign_y, y1 = y0 + SIGN_H, n = digits + 1, cw = n * FONT_W * 3, R = 10, x = (SIGN_X0 + SIGN_X1 - cw - 8 - 2 * R) / 2;
    rrect(f, SIGN_X0 - 2, y0 - 2, SIGN_X1 + 2, y1 + 2, 5, r_mix(card, pal[K_BG], 0.35f));
    rrect(f, SIGN_X0, y0, SIGN_X1, y1, 4, card);
    r_text(f, x, (y0 + y1 - FONT_H * 3) / 2 + 1, d, n, 3, 0, LCD_W, ink);
    cr_wipe(d, sizeof d);
    float left = P->sign_left;
    pie(f, x + cw + 8 + R, (y0 + y1) / 2.f, R, left, card, left > 0.25f ? r_mix(ink, card, 0.55f) : pal[K_NOSE], ink);
}

static void prompt(uint16_t *f) {
    if (P->bar > 0.01f) {
        float x0 = 36, w = 168, y = 7, l = clampf(P->bar_left, 0, 1);
        uint16_t c = P->res == PR_APPROVE ? pal[K_LEAF] : P->res == PR_DECLINE ? pal[K_CAM]
                                                                              : r_mix(pal[K_METER], pal[K_CAM], P->bar_tint);
        line(f, x0, y, x0 + w, y, 2.5f, pal[K_TRACK], P->bar);
        if (P->bar_shim > 0.01f) {
            float a = P->bar_shim * P->bar, sw = 0.3f, cx = -sw / 2 + P->shim_x * (1 + sw);
            line(f, x0, y, x0 + w, y, 2.5f, c, a * 0.25f);
            float s0 = clampf(cx - sw / 2, 0, 1), s1 = clampf(cx + sw / 2, 0, 1);
            if (s1 - s0 > 0.01f)
                line(f, x0 + w * s0, y, x0 + w * s1, y, 2.5f, c, a);
        }
        if (l > 0.005f && P->bar_shim < 0.99f)
            line(f, x0, y, x0 + w * l, y, 2.5f, c, P->bar * (1 - P->bar_shim));
    }
    if (P->icon > 0.01f) {
        float x = 204, y = 36 + P->icon_dy;
        uint16_t c = r_mix(pal[K_METER], pal[K_TRACK], P->icon_grey);
        if (P->icon_kind == PK_GPG)
            pen_icon(f, x, y, c, P->icon);
        else if (P->icon_kind == PK_RESET)
            warn_icon(f, x, y, r_mix(c, pal[K_CAM], 1 - P->icon_grey), P->icon);
        else if (P->icon_kind == PK_EXPORT)
            export_icon(f, x, y, c, P->icon);
        else if (P->icon_kind == PK_IMPORT)
            import_icon(f, x, y, r_mix(c, pal[K_CAM], 1 - P->icon_grey), P->icon);
        else if (P->icon_kind == PK_DELETE)
            trash_icon(f, x, y, c, P->icon);
        else if (P->icon_kind == PK_TOTP)
            clock_icon(f, x, y, c, P->icon);
        else
            key_icon(f, x, y, c, P->icon);
    }
    if (P->check > 0.01f) {
        poly_t ck = {.n = 3, .hw = 1.8f};
        float x = 204, y = 30;
        ck.p[0][0] = x - 6, ck.p[0][1] = y;
        ck.p[1][0] = x - 1.5f, ck.p[1][1] = y + 5;
        ck.p[2][0] = x + 7, ck.p[2][1] = y - 6;
        r_stroke(f, &ck, pal[K_LEAF], P->check);
    }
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

    float ma = P->meter * (1 - P->bar);
    if (ma > 0.01f) {
        float v = clampf(P->meter_v, 0, 1.5f), w = 76, x0 = 120 - w / 2, y = 9;
        line(f, x0, y, x0 + w * fmaxf(v, 1), y, 3, pal[K_TRACK], ma);
        if (v > 0.005f)
            line(f, x0, y, x0 + w * fminf(v, 1), y, 3, pal[K_METER], ma);
        if (v > 1.005f)
            line(f, x0 + w, y, x0 + w * v, y, 3, pal[K_OVER], ma);
    }
    prompt(f);

    dot(f, 225, 12, 4, pal[K_DOT], P->dot);
    dot(f, 14, 12, 3.5f, pal[K_MIC], P->mic);
    dot(f, P->mic > 0.01f ? 26 : 14, 12, 3.5f, pal[K_CAM], P->cam);

    if (P->bolt > 0.01f) {
        poly_t b = {.n = 4, .hw = 1.4f};
        float x = 205, y = 30;
        b.p[0][0] = x + 3, b.p[0][1] = y - 9;
        b.p[1][0] = x - 3, b.p[1][1] = y + 1;
        b.p[2][0] = x + 3, b.p[2][1] = y - 1;
        b.p[3][0] = x - 3, b.p[3][1] = y + 9;
        r_stroke(f, &b, pal[K_YELLOW], P->bolt);
    }

    if (P->unplug > 0.01f) {
        poly_t b = {.n = 4, .hw = 1.4f};
        float x = 205 + 2 * P->unplug_k, y = 30 + 14 * P->unplug_k * P->unplug_k;
        b.p[0][0] = x + 3, b.p[0][1] = y - 9;
        b.p[1][0] = x - 3, b.p[1][1] = y + 1;
        b.p[2][0] = x + 3, b.p[2][1] = y - 1;
        b.p[3][0] = x - 3, b.p[3][1] = y + 9;
        r_stroke(f, &b, pal[K_LINE], P->unplug);
    }

    if (P->leaf > 0.01f) {
        float k = P->glyph_k, x = 205 + 4 * sinf(k * 7), y = 26 + 12 * k, a = 0.5f + 0.35f * sinf(k * 7);
        float ca = cosf(a), sa = sinf(a);
        poly_t l = {.n = 11, .hw = 1.2f};
        for (int i = 0; i < 11; i++) {
            float u = i < 6 ? i / 5.f : (10 - i) / 5.f, side = i < 6 ? 1 : -1;
            float lx = -7 + 14 * u, ly = side * 4.2f * sinf(u * PI);
            l.p[i][0] = x + lx * ca - ly * sa, l.p[i][1] = y + lx * sa + ly * ca;
        }
        r_stroke(f, &l, pal[K_LEAF], P->leaf);
        line(f, x - 9 * ca, y - 9 * sa, x + 4 * ca, y + 4 * sa, 0.8f, pal[K_LEAF], P->leaf);
    }

    if (P->flame > 0.01f) {
        float k = P->glyph_k, x = 205, y = 30, fl = 1 + 0.12f * sinf(k * 60) + 0.08f * sinf(k * 37);
        poly_t l = {.n = 12, .hw = 1.3f};
        for (int i = 0; i < 12; i++) {
            float a = i * 2 * PI / 11, r = 5.5f;
            float px = r * sinf(a), py = r * cosf(a);
            if (py < 0)
                px *= 1 + py / r * 0.85f, py *= 2.1f * fl;
            l.p[i][0] = x + px, l.p[i][1] = y + 2 + py;
        }
        r_stroke(f, &l, pal[K_FLAME], P->flame);
        dot(f, x, y + 3, 1.8f, pal[K_YELLOW], P->flame);
    }

    if (P->question > 0.01f) {
        poly_t q = {.n = 8, .hw = 1.4f};
        float x = 186, y = 26;
        for (int k = 0; k < 7; k++) {
            float a = PI + k * (PI * 1.25f) / 6;
            q.p[k][0] = x + 5 * cosf(a), q.p[k][1] = y - 4 + 5 * sinf(a);
        }
        q.p[7][0] = x, q.p[7][1] = y + 5;
        r_stroke(f, &q, pal[K_YELLOW], P->question);
        dot(f, x, y + 10, 1.6f, pal[K_YELLOW], P->question);
    }

    if (P->sweat >= 0) {
        float k = P->sweat / 1.6f, sx, sy;
        at(52, -26 + 22 * k, &sx, &sy);
        float a = k < 0.15f ? k / 0.15f : k > 0.8f ? (1 - k) / 0.2f : 1;
        tri_t tip = {{sx - 2.6f, sy, sx + 2.6f, sy, sx, sy - 6}};
        r_tri_init(&tip, 0.4f);
        dot(f, sx, sy + 0.5f, 3, pal[K_SWEAT], a);
        if (a > 0.5f)
            r_triangle(f, &tip, NULL, pal[K_SWEAT]);
    }
}

void draw_cat(uint16_t *f, const pose_t *p) {
    P = p;
    ct = cosf(p->tilt);
    st = sinf(p->tilt);
    r_clear(f, pal[K_BG]);

    ell_t head = {p->hx, p->hy, 64 * p->sx, 52 * p->sy};
    ears(f, &head);
    r_ellipse(f, &head, NULL, pal[K_FUR], 1);
    for (int i = 0; i < 2; i++) {
        float bx, by;
        at((i ? 1 : -1) * 38, 10, &bx, &by);
        ell_t blush = {bx, by, 8 * p->sx, 4.5f * p->sy};
        r_ellipse(f, &blush, NULL, pal[K_INNER], p->blush);
    }
    eyes(f);
    mouth(f);
    whiskers(f);
    sign(f);
    paws(f);
    overlays(f);
}
