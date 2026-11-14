#include <math.h>

#include "gfx.h"
#include "pico/rand.h"
#include "pico/stdlib.h"

#define RGB(h) (uint16_t)((((h) >> 19 & 0x1F) << 11) | (((h) >> 10 & 0x3F) << 5) | ((h) >> 3 & 0x1F))

#define C_BASE RGB(0x1e1e2e)
#define C_MANTLE RGB(0x181825)
#define C_CRUST RGB(0x11111b)
#define C_FUR RGB(0xcdd6f4)
#define C_RIM RGB(0xa6adc8)
#define C_PINK RGB(0xf5c2e7)
#define C_RED RGB(0xf38ba8)
#define C_GREEN RGB(0xa6e3a1)
#define C_LINE RGB(0x7f849c)
#define C_TOE RGB(0x9399b2)
#define C_LASH RGB(0x585b70)

#define SYNC_LINE 280
#define DT (1.f / 58.8f)
#define HEAD_Y 106.f

static uint16_t fb[2][NAT_W * NAT_H];
static uint32_t rng;

static float rnd(void) { return (xs(&rng) >> 8) * (1.f / 16777216.f); }
static float range(float a, float b) { return a + (b - a) * rnd(); }
static float clampf(float v, float a, float b) { return v < a ? a : v > b ? b : v; }
static float ease_io(float p) { return p < .5f ? 4 * p * p * p : 1 - powf(-2 * p + 2, 3) / 2; }

static inline uint16_t blend(uint16_t a, uint16_t b, int t) {
    int ra = a >> 11, ga = (a >> 5) & 63, ba = a & 31;
    int rb = b >> 11, gb = (b >> 5) & 63, bb = b & 31;
    return ((ra + (((rb - ra) * t) >> 8)) << 11) | ((ga + (((gb - ga) * t) >> 8)) << 5) | (ba + (((bb - ba) * t) >> 8));
}

static inline void plot(uint16_t *f, int x, int y, uint16_t c, float cov) {
    uint16_t *p = &f[x * NAT_W + NAT_W - 1 - y];
    *p = cov >= 0.996f ? c : blend(*p, c, (int)(cov * 256));
}

typedef float (*sdf_t)(float x, float y, const void *u);

static void fill(uint16_t *f, float bx0, float by0, float bx1, float by1, sdf_t fn, const void *u, uint16_t c,
                 float alpha) {
    int x0 = fmaxf(floorf(bx0) - 1, 0), x1 = fminf(ceilf(bx1) + 1, LCD_W - 1);
    int y0 = fmaxf(floorf(by0) - 1, 0), y1 = fminf(ceilf(by1) + 1, LCD_H - 1);
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) {
            float cov = 0.5f - fn(x, y, u);
            if (cov > 0)
                plot(f, x, y, c, fminf(cov, 1) * alpha);
        }
}

static float sd_ell(float px, float py, float cx, float cy, float rx, float ry) {
    float x = px - cx, y = py - cy, ax = x / rx, ay = y / ry;
    float k0 = sqrtf(ax * ax + ay * ay), k1 = sqrtf(ax * ax / (rx * rx) + ay * ay / (ry * ry));
    return k1 > 1e-6f ? k0 * (k0 - 1) / k1 : -fminf(rx, ry);
}

static float sd_seg(float px, float py, float ax, float ay, float bx, float by) {
    float pax = px - ax, pay = py - ay, bax = bx - ax, bay = by - ay;
    float h = clampf((pax * bax + pay * bay) / (bax * bax + bay * bay + 1e-9f), 0, 1);
    float dx = pax - bax * h, dy = pay - bay * h;
    return sqrtf(dx * dx + dy * dy);
}

typedef struct ell {
    float cx, cy, rx, ry;
} ell_t;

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

static void ell_fill(uint16_t *f, const ell_t *e, float grow, const ell_t *clip, float ly, uint16_t c, float alpha) {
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
        for (int x = x0; x <= x1; x++) {
            if (solid && x >= ilo && x <= ihi) {
                plot(f, x, y, c, alpha);
                continue;
            }
            float d = sd_ell(x, y, e->cx, e->cy, e->rx, e->ry) - grow;
            if (clip)
                d = fmaxf(d, sd_ell(x, y, clip->cx, clip->cy, clip->rx, clip->ry));
            d = fmaxf(d, y - ly);
            float cov = 0.5f - d;
            if (cov > 0)
                plot(f, x, y, c, fminf(cov, 1) * alpha);
        }
    }
}

static void ellipse(uint16_t *f, const ell_t *e, const ell_t *clip, uint16_t c, float alpha) {
    ell_fill(f, e, 0, clip, INFINITY, c, alpha);
}

typedef struct {
    float v[6], r, n[3][3];
} tri_t;

static void tri_init(tri_t *t, float r) {
    float o = (t->v[2] - t->v[0]) * (t->v[5] - t->v[1]) - (t->v[3] - t->v[1]) * (t->v[4] - t->v[0]);
    for (int i = 0; i < 3; i++) {
        float ax = t->v[2 * i], ay = t->v[2 * i + 1], bx = t->v[(2 * i + 2) % 6], by = t->v[(2 * i + 3) % 6];
        float nx = -(by - ay), ny = bx - ax, l = hypotf(nx, ny) * (o > 0 ? 1 : -1);
        t->n[i][0] = nx / l;
        t->n[i][1] = ny / l;
        t->n[i][2] = -(t->n[i][0] * ax + t->n[i][1] * ay);
    }
    t->r = r;
}

static float sd_tri(float px, float py, const float *v) {
    float e0x = v[2] - v[0], e0y = v[3] - v[1], e1x = v[4] - v[2], e1y = v[5] - v[3], e2x = v[0] - v[4], e2y = v[1] - v[5];
    float v0x = px - v[0], v0y = py - v[1], v1x = px - v[2], v1y = py - v[3], v2x = px - v[4], v2y = py - v[5];
    float h0 = clampf((v0x * e0x + v0y * e0y) / (e0x * e0x + e0y * e0y), 0, 1);
    float h1 = clampf((v1x * e1x + v1y * e1y) / (e1x * e1x + e1y * e1y), 0, 1);
    float h2 = clampf((v2x * e2x + v2y * e2y) / (e2x * e2x + e2y * e2y), 0, 1);
    float q0x = v0x - e0x * h0, q0y = v0y - e0y * h0, q1x = v1x - e1x * h1, q1y = v1y - e1y * h1;
    float q2x = v2x - e2x * h2, q2y = v2y - e2y * h2;
    float s = e0x * e2y - e0y * e2x > 0 ? 1 : -1;
    float d = fminf(fminf(q0x * q0x + q0y * q0y, q1x * q1x + q1y * q1y), q2x * q2x + q2y * q2y);
    float g = fminf(fminf(s * (v0x * e0y - v0y * e0x), s * (v1x * e1y - v1y * e1x)), s * (v2x * e2y - v2y * e2x));
    return -sqrtf(d) * (g > 0 ? 1 : -1);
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

static void triangle(uint16_t *f, const tri_t *t, uint16_t c) {
    float y0f = fminf(fminf(t->v[1], t->v[3]), t->v[5]) - t->r, y1f = fmaxf(fmaxf(t->v[1], t->v[3]), t->v[5]) + t->r;
    int y0 = fmaxf(floorf(y0f) - 1, 0), y1 = fminf(ceilf(y1f) + 1, LCD_H - 1);
    for (int y = y0; y <= y1; y++) {
        float olo, ohi, ilo = 1, ihi = 0;
        if (!tri_span(t, y, -t->r - 0.5f, &olo, &ohi))
            continue;
        bool solid = tri_span(t, y, 0.5f, &ilo, &ihi);
        int x0 = fmaxf(ceilf(olo), 0), x1 = fminf(floorf(ohi), LCD_W - 1);
        for (int x = x0; x <= x1; x++) {
            if (solid && x >= ilo && x <= ihi) {
                plot(f, x, y, c, 1);
                continue;
            }
            float cov = 0.5f - (sd_tri(x, y, t->v) - t->r);
            if (cov > 0)
                plot(f, x, y, c, fminf(cov, 1));
        }
    }
}

typedef struct {
    float p[12][2];
    int n;
    float hw;
} poly_t;

static float poly_fn(float x, float y, const void *u) {
    const poly_t *l = u;
    float d = INFINITY;
    for (int i = 0; i + 1 < l->n; i++)
        d = fminf(d, sd_seg(x, y, l->p[i][0], l->p[i][1], l->p[i + 1][0], l->p[i + 1][1]));
    return d - l->hw;
}

static void stroke(uint16_t *f, const poly_t *l, uint16_t c, float alpha) {
    float x0 = INFINITY, y0 = INFINITY, x1 = -INFINITY, y1 = -INFINITY;
    for (int i = 0; i < l->n; i++) {
        x0 = fminf(x0, l->p[i][0]);
        x1 = fmaxf(x1, l->p[i][0]);
        y0 = fminf(y0, l->p[i][1]);
        y1 = fmaxf(y1, l->p[i][1]);
    }
    fill(f, x0 - l->hw, y0 - l->hw, x1 + l->hw, y1 + l->hw, poly_fn, l, c, alpha);
}

static float t;
static float head_y = 120, head_v, paw_y = 40, paw_v, paw_delay = 0.25f;
static float gaze, gaze_from, gaze_to, gaze_t = 1, gaze_dur = 1, gaze_hold = 1.5f;
static float blink_t = -1, blink_next = 2;
static int blink_slow;
static float ear_t[2] = {9, 9}, ear_next = 4;
static float wh_t = 9, wh_next = 6;
static float yawn_t = -1, yawn_next = 12;

static void spring(float *x, float *v, float w, float z) {
    *v += (-w * w * *x - 2 * z * w * *v) * DT;
    *x += *v * DT;
}

static void start_blink(bool slow) {
    blink_t = 0;
    blink_slow = slow;
}

static float blink_amt(void) {
    if (blink_t < 0)
        return 0;
    if (blink_slow) {
        if (blink_t < 0.5f)
            return ease_io(blink_t / 0.5f);
        if (blink_t < 1.0f)
            return 1;
        return 1 - ease_io(clampf((blink_t - 1.0f) / 0.6f, 0, 1));
    }
    float p = blink_t / 0.18f;
    if (p < 0.4f)
        return ease_io(p / 0.4f);
    if (p < 0.55f)
        return 1;
    return 1 - ease_io(clampf((p - 0.55f) / 0.45f, 0, 1));
}

static float yawn_amt(void) {
    if (yawn_t < 0)
        return 0;
    if (yawn_t < 0.5f)
        return ease_io(yawn_t / 0.5f);
    if (yawn_t < 1.4f)
        return 1;
    return 1 - ease_io(clampf((yawn_t - 1.4f) / 0.5f, 0, 1));
}

static float ear_angle(int i) { return 0.32f * expf(-ear_t[i] * 7) * sinf(ear_t[i] * 28); }
static float whisker_angle(void) { return 0.10f * expf(-wh_t * 5) * sinf(wh_t * 38); }

static void update(void) {
    t += DT;
    spring(&head_y, &head_v, 13, 0.42f);
    if (paw_delay > 0)
        paw_delay -= DT;
    else
        spring(&paw_y, &paw_v, 16, 0.38f);

    if (gaze_t < gaze_dur) {
        gaze_t += DT;
        gaze = gaze_from + (gaze_to - gaze_from) * ease_io(fminf(gaze_t / gaze_dur, 1));
    } else if ((gaze_hold -= DT) <= 0) {
        static const float spots[] = {-1, -0.55f, 0, 0, 0.55f, 1};
        float to;
        do
            to = spots[xs(&rng) % 6];
        while (to == gaze_to);
        gaze_from = gaze;
        gaze_to = to;
        gaze_t = 0;
        gaze_dur = range(0.3f, 0.55f);
        gaze_hold = range(1, 3.5f);
        if (rnd() < 0.4f && blink_t < 0 && yawn_t < 0)
            start_blink(false);
    }

    if (blink_t >= 0) {
        blink_t += DT;
        if (blink_t > (blink_slow ? 1.6f : 0.18f)) {
            blink_t = -1;
            if (!blink_slow && rnd() < 0.15f)
                blink_next = 0.12f;
        }
    } else if ((blink_next -= DT) <= 0 && yawn_t < 0) {
        start_blink(rnd() < 0.12f);
        blink_next = range(2.5f, 6);
    }

    for (int i = 0; i < 2; i++)
        ear_t[i] += DT;
    if ((ear_next -= DT) <= 0) {
        int i = xs(&rng) & 1;
        ear_t[i] = 0;
        if (rnd() < 0.2f)
            ear_t[!i] = 0;
        ear_next = range(3, 9);
    }

    wh_t += DT;
    if ((wh_next -= DT) <= 0) {
        wh_t = 0;
        wh_next = range(4, 10);
    }

    if (yawn_t >= 0) {
        yawn_t += DT;
        if (yawn_t > 1.9f) {
            yawn_t = -1;
            wh_t = 0;
        }
    } else if ((yawn_next -= DT) <= 0 && blink_t < 0) {
        yawn_t = 0;
        yawn_next = range(40, 80);
    }
}

static void draw(uint16_t *f) {
    clear(f, C_BASE);

    float b = sinf(t * 6.2831853f / 3.8f), m = yawn_amt(), lid = blink_amt();
    float s = clampf(-head_v * 0.0006f, -0.12f, 0.12f);
    float sy = 1 + s + 0.008f * b, sx = 1 - 0.7f * s;
    float hx = 120 + gaze * 3, hy = HEAD_Y + head_y - m * 3 + 0.5f * b, fx = hx + gaze * 5;
#define FX(lx) (fx + (lx) * sx)
#define FY(ly) (hy + (ly) * sy)

    for (int i = 0; i < 2; i++) {
        float sg = i ? 1 : -1, a = sg * (ear_angle(i) + m * 0.18f), ca = cosf(a), sa = sinf(a);
        static const float ear[3][2] = {{-60, -24}, {-14, -50}, {-48, -82}};
        float px = -sg * (ear[0][0] + ear[1][0]) / 2, py = (ear[0][1] + ear[1][1]) / 2;
        float pts[3][2], gx = 0, gy = 0;
        for (int k = 0; k < 3; k++) {
            float dx = -sg * ear[k][0] - px, dy = ear[k][1] - py;
            pts[k][0] = px + ca * dx - sa * dy;
            pts[k][1] = py + sa * dx + ca * dy;
            gx += pts[k][0] / 3;
            gy += pts[k][1] / 3;
        }
        tri_t outer, inner;
        for (int k = 0; k < 3; k++) {
            outer.v[2 * k] = hx + gaze * 1.5f + pts[k][0] * sx;
            outer.v[2 * k + 1] = hy + pts[k][1] * sy;
            inner.v[2 * k] = hx + gaze * 1.5f + (gx + (pts[k][0] - gx) * 0.55f) * sx;
            inner.v[2 * k + 1] = hy + (gy + 3 + (pts[k][1] - gy) * 0.55f) * sy;
        }
        tri_init(&outer, 5);
        tri_init(&inner, 3);
        triangle(f, &outer, C_FUR);
        triangle(f, &inner, C_PINK);
    }

    ell_t head = {hx, hy, 64 * sx, 52 * sy};
    ellipse(f, &head, NULL, C_FUR, 1);

    for (int i = 0; i < 2; i++) {
        float sg = i ? 1 : -1;
        ell_t blush = {FX(sg * 38), FY(10), 8 * sx, 4.5f * sy};
        ellipse(f, &blush, NULL, C_PINK, 0.45f);
    }

    float lv = fmaxf(lid, clampf(m * 1.2f, 0, 1));
    for (int i = 0; i < 2; i++) {
        float sg = i ? 1 : -1, ex = FX(sg * 24), ey = FY(-4), erx = 9.5f * sx, ery = 11.5f * sy;
        ell_t eye = {ex, ey, erx, ery};
        ellipse(f, &eye, NULL, C_GREEN, 1);
        ell_t pupil = {ex + gaze * 2.8f, ey + 0.5f, 3.4f, 8 * sy};
        ellipse(f, &pupil, &eye, C_CRUST, 1);
        ell_t shine = {ex - 2.8f + gaze * 1.2f, ey - 4.5f, 2.3f, 2.3f};
        ellipse(f, &shine, &eye, C_FUR, 1);
        if (lv > 0.01f)
            ell_fill(f, &eye, 0.9f, NULL, ey - ery - 1 + lv * (2 * ery + 2), C_FUR, 1);
        if (lv > 0.7f) {
            poly_t lash = {.n = 9, .hw = 0.8f};
            for (int k = 0; k < 9; k++) {
                float u = (k - 4) / 4.f;
                lash.p[k][0] = ex + u * 8 * sx;
                lash.p[k][1] = m > 0.4f ? ey + 1 - 4 * (1 - fabsf(u)) : ey + 2 + 2.5f * (1 - u * u);
            }
            stroke(f, &lash, C_LASH, (lv - 0.7f) / 0.3f);
        }
    }

    tri_t nose = {{FX(-4.5f), FY(6.5f), FX(4.5f), FY(6.5f), FX(0), FY(11)}};
    tri_init(&nose, 1.4f);
    triangle(f, &nose, C_RED);

    float ma = clampf(1 - m * 4, 0, 1);
    if (ma > 0)
        for (int i = 0; i < 2; i++) {
            float sg = i ? 1 : -1;
            poly_t arc = {.n = 7, .hw = 0.65f};
            for (int k = 0; k < 7; k++) {
                float a = k * 3.1415926f / 6;
                arc.p[k][0] = FX(sg * 3.2f + 3.2f * cosf(a));
                arc.p[k][1] = FY(12 + 3.2f * sinf(a));
            }
            stroke(f, &arc, C_LINE, ma);
        }
    if (m > 0.02f) {
        ell_t mouth = {FX(0), FY(17 + 2 * m), 6.5f * m * sx, 8.5f * m * sy};
        ellipse(f, &mouth, NULL, C_MANTLE, 1);
        ell_t tongue = {FX(0), FY(17 + 2 * m) + 4.5f * m * sy, 4.2f * m, 3.6f * m};
        ellipse(f, &tongue, &mouth, C_PINK, 1);
    }

    float w = whisker_angle() + m * 0.12f;
    for (int i = 0; i < 2; i++) {
        float sg = i ? 1 : -1;
        for (int k = 0; k < 2; k++) {
            float a = (k ? 0.06f : -0.16f) - w;
            poly_t wh = {.n = 2, .hw = 0.6f};
            wh.p[0][0] = FX(sg * 30);
            wh.p[0][1] = FY(8 + k * 5);
            wh.p[1][0] = wh.p[0][0] + sg * cosf(a) * 28;
            wh.p[1][1] = wh.p[0][1] + sinf(a) * 28;
            stroke(f, &wh, C_LINE, 1);
        }
    }

    for (int i = 0; i < 2; i++) {
        float sg = i ? 1 : -1, pcx = 120 + sg * 36 + gaze * 2, pcy = 131 + paw_y;
        ell_t rim = {pcx, pcy, 15.2f, 12.2f}, paw = {pcx, pcy, 14, 11};
        ellipse(f, &rim, NULL, C_RIM, 1);
        ellipse(f, &paw, NULL, C_FUR, 1);
        for (int k = -1; k <= 1; k += 2) {
            poly_t toe = {.n = 2, .hw = 0.55f};
            toe.p[0][0] = toe.p[1][0] = pcx + k * 4;
            toe.p[0][1] = pcy - 8;
            toe.p[1][1] = pcy - 3.5f;
            stroke(f, &toe, C_TOE, 1);
        }
    }
#undef FX
#undef FY
}

int main(void) {
    stdio_init_all();
    lcd_init();
    lcd_backlight(90);
    rng = get_rand_32() | 1;

    int back = 0;
    while (true) {
        draw(fb[back]);
        lcd_sync(SYNC_LINE);
        lcd_push(fb[back]);
        back ^= 1;
        update();
    }
}
