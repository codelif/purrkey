#include "osu.h"

#include <math.h>
#include <string.h>

#include "lcd.h"
#include "pico/stdlib.h"
#include "prompt.h"
#include "proto.h"
#include "render.h"
#include "theme.h"

#define NOBJ 96
#define NPTS 16384
#define NBURST 16
#define K (135.f / 384)
#define PF_X (LCD_W / 2.f - 256 * K)
#define PF_Y (LCD_H / 2.f - 192 * K)
#define SNAP_MS 200
#define SLEW 0.15f
#define CUR_STALE_US 1000000
#define FADE_OUT 150.f
// host sends a clock every ~100 ms while osu runs, so silence this long means it died
#define SILENT_US 5000000

typedef struct {
    int32_t t, end;
    float x, y, ex, ey;
    int idx;
    uint32_t pts;
    uint16_t npts, got;
    uint8_t kind, col, spans, res;
    float res_at;
} obj_t;

typedef struct {
    float x, y, age;
    uint8_t type, col;
} burst_t;

static cat_osu_map_t m;
static bool have_map;
static obj_t objs[NOBJ];
static int16_t pool[NPTS][2];
static uint32_t pool_head;
static burst_t bursts[NBURST];
static uint16_t cols[8];
static uint16_t pal_seen[3];
static uint64_t heard;

static struct {
    double ms, rate;
    uint64_t at;
    bool paused, kiai, brk, std, valid;
    float beat_ms;
    int32_t beat_t0;
    int64_t last_beat;
} clk = {.last_beat = INT64_MIN};

static struct {
    float sx, sy, su, sv, x, y, u, v;
    int n;
    uint8_t flags;
    uint64_t at;
} cur;

static float sx(float ox) { return PF_X + ox * K; }
static float sy(float oy) { return PF_Y + oy * K; }

static double song_ms(void) {
    if (!clk.valid)
        return 0;
    if (clk.paused)
        return clk.ms;
    return clk.ms + (time_us_64() - clk.at) / 1000.0 * clk.rate;
}

static void rgb_hsl(float r, float g, float b, float *h, float *s, float *l) {
    float mx = fmaxf(r, fmaxf(g, b)), mn = fminf(r, fminf(g, b)), d = mx - mn;
    *l = (mx + mn) / 2;
    *s = d < 1e-4f ? 0 : d / (1 - fabsf(2 * *l - 1));
    if (d < 1e-4f)
        *h = 0;
    else if (mx == r)
        *h = fmodf((g - b) / d + 6, 6) / 6;
    else if (mx == g)
        *h = ((b - r) / d + 2) / 6;
    else
        *h = ((r - g) / d + 4) / 6;
}

static float hue(float p, float q, float t) {
    t = t < 0 ? t + 1 : t > 1 ? t - 1 : t;
    return t < 1.f / 6 ? p + (q - p) * 6 * t : t < 0.5f ? q : t < 2.f / 3 ? p + (q - p) * (2.f / 3 - t) * 6 : p;
}

static uint16_t hsl565(float h, float s, float l) {
    float q = l < 0.5f ? l * (1 + s) : l + s - l * s, p = 2 * l - q;
    int r = hue(p, q, h + 1.f / 3) * 31 + 0.5f, g = hue(p, q, h) * 63 + 0.5f, b = hue(p, q, h - 1.f / 3) * 31 + 0.5f;
    return r << 11 | g << 5 | b;
}

static void c565(uint16_t c, float *r, float *g, float *b) {
    *r = (c >> 11) / 31.f, *g = ((c >> 5) & 63) / 63.f, *b = (c & 31) / 31.f;
}

// keep the map's hue, borrow saturation and lightness from the theme's accents
static void fit_colours(void) {
    if (pal_seen[0] == pal[K_NOTE] && pal_seen[1] == pal[K_SWEAT] && pal_seen[2] == pal[K_FLAME])
        return;
    pal_seen[0] = pal[K_NOTE], pal_seen[1] = pal[K_SWEAT], pal_seen[2] = pal[K_FLAME];
    float ts = 0, tl = 0;
    for (int i = 0; i < 3; i++) {
        float r, g, b, h, s, l;
        c565(pal_seen[i], &r, &g, &b);
        rgb_hsl(r, g, b, &h, &s, &l);
        ts += s / 3, tl += l / 3;
    }
    for (int i = 0; i < 8; i++) {
        float h, s, l;
        rgb_hsl(m.pal[i][0] / 255.f, m.pal[i][1] / 255.f, m.pal[i][2] / 255.f, &h, &s, &l);
        cols[i] = s < 0.08f ? hsl565(0, 0, tl) : hsl565(h, ts, tl);
    }
}

static void reset(void) {
    memset(objs, 0, sizeof objs);
    for (int i = 0; i < NOBJ; i++)
        objs[i].idx = -1;
    memset(bursts, 0, sizeof bursts);
    pool_head = 0;
}

static obj_t *find(int idx) {
    obj_t *o = &objs[idx % NOBJ];
    return o->idx == idx ? o : NULL;
}

static void on_clock(const cat_osu_clock_t *c) {
    uint64_t now = time_us_64();
    double pred = song_ms();
    bool snap = !clk.valid || c->flags & OF_PAUSED || clk.paused || fabs(c->ms - pred) > SNAP_MS || c->rate != clk.rate;
    clk.ms = snap ? c->ms : pred + (c->ms - pred) * SLEW;
    clk.at = now, clk.valid = true;
    clk.rate = c->rate > 0 ? c->rate : 1;
    clk.paused = c->flags & OF_PAUSED, clk.kiai = c->flags & OF_KIAI, clk.brk = c->flags & OF_BREAK;
    clk.std = c->flags & OF_STD;
    clk.beat_ms = c->beat_ms, clk.beat_t0 = c->beat_t0;
    m.scene = c->scene;
}

static void burst(obj_t *o, uint8_t type) {
    burst_t *b = &bursts[0];
    for (int i = 0; i < NBURST; i++)
        if (bursts[i].age > b->age || !bursts[i].type) {
            b = &bursts[i];
            if (!b->type)
                break;
        }
    float x = o->x, y = o->y;
    if (o->kind == OK_SLIDER && type == OE_BREAK) {
        double p = (song_ms() - o->t) / fmax(1, o->end - o->t) * o->spans;
        if (p >= 0 && o->got) {
            int sp = (int)p;
            float f = p - sp;
            if (sp >= o->spans)
                sp = o->spans - 1, f = 1;
            if (sp & 1)
                f = 1 - f;
            int k = f * (o->got - 1);
            x += pool[(o->pts + k) % NPTS][0] / (float)OSU_FX;
            y += pool[(o->pts + k) % NPTS][1] / (float)OSU_FX;
        }
    }
    *b = (burst_t){x, y, 0, type, o->col};
}

void osu_packet(uint8_t type, const uint8_t *d, size_t n) {
    heard = time_us_64();
    switch (type) {
    case P_OSU_MAP:
        if (n == sizeof m) {
            memcpy(&m, d, n);
            have_map = m.scene != OS_OFF;
            pal_seen[0] = pal_seen[1] = pal_seen[2] = 0;
            reset();
            if (!have_map)
                clk.valid = false;
        }
        break;
    case P_OSU_CLOCK:
        if (n == sizeof(cat_osu_clock_t)) {
            cat_osu_clock_t c;
            memcpy(&c, d, n);
            if (c.gen == m.gen)
                on_clock(&c);
        }
        break;
    case P_OSU_OBJ: {
        cat_osu_objs_t b;
        if (n < offsetof(cat_osu_objs_t, o) || n > sizeof b)
            break;
        memcpy(&b, d, n);
        if (b.gen != m.gen || n != offsetof(cat_osu_objs_t, o) + b.n * sizeof b.o[0])
            break;
        for (int i = 0; i < b.n; i++) {
            const cat_osu_obj_t *s = &b.o[i];
            obj_t *o = &objs[s->idx % NOBJ];
            *o = (obj_t){s->t,           s->end, s->x / (float)OSU_FX, s->y / (float)OSU_FX, s->ex / (float)OSU_FX,
                         s->ey / (float)OSU_FX, s->idx, pool_head,     s->npts,              0,
                         s->kind,        s->col, s->spans ? s->spans : 1, 0, 0};
            if (s->npts > NPTS / 4)
                o->npts = 0;
            pool_head = (pool_head + o->npts) % NPTS;
        }
        break;
    }
    case P_OSU_PATH: {
        cat_osu_path_t p;
        if (n < offsetof(cat_osu_path_t, p) || n > sizeof p)
            break;
        memcpy(&p, d, n);
        obj_t *o = find(p.idx);
        if (p.gen != m.gen || !o || p.off != o->got || p.off + p.n > o->npts)
            break;
        for (int i = 0; i < p.n; i++) {
            pool[(o->pts + p.off + i) % NPTS][0] = p.p[i][0];
            pool[(o->pts + p.off + i) % NPTS][1] = p.p[i][1];
        }
        o->got += p.n;
        break;
    }
    case P_OSU_CUR:
        if (n == sizeof(cat_osu_cur_t)) {
            cat_osu_cur_t c;
            memcpy(&c, d, n);
            cur.flags = c.flags;
            cur.at = time_us_64();
            if (c.flags & OC_NEAR) {
                cur.sx += c.x / (float)OSU_FX, cur.sy += c.y / (float)OSU_FX;
                cur.su += c.u / 65535.f, cur.sv += c.v / 65535.f;
                cur.n++;
            }
        }
        break;
    case P_OSU_EVT:
        if (n == sizeof(cat_osu_evt_t)) {
            cat_osu_evt_t e;
            memcpy(&e, d, n);
            if (e.gen != m.gen)
                break;
            obj_t *o = find(e.idx);
            if (o && e.type >= OE_300 && e.type <= OE_BREAK) {
                if (e.type != OE_BREAK)
                    o->res = e.type, o->res_at = song_ms();
                burst(o, e.type);
            }
        }
        break;
    }
}

bool osu_active(void) {
    if (have_map && time_us_64() - heard > SILENT_US) {
        have_map = false, clk.valid = false;
        reset();
    }
    return have_map && m.scene != OS_OFF;
}

static bool cursor_live(void) { return osu_active() && (cur.flags & OC_NEAR) && time_us_64() - cur.at < CUR_STALE_US; }

bool osu_gaze(float *gx, float *gy) {
    if (!cursor_live() || !((cur.flags & OC_FOCUS) || m.scene == OS_PLAY))
        return false;
    *gx = cur.u * 2 - 1, *gy = cur.v * 2 - 1;
    return true;
}

bool osu_beat(float *period) {
    if (!osu_active() || !clk.valid || clk.paused || clk.beat_ms < 50)
        return false;
    double t = song_ms();
    int64_t n = (int64_t)floor((t - clk.beat_t0) / clk.beat_ms);
    bool hit = n != clk.last_beat && clk.last_beat != INT64_MIN;
    clk.last_beat = n;
    float p = clk.beat_ms / clk.rate;
    while (p < 250)
        p *= 2;
    while (p > 1500)
        p /= 2;
    *period = p / 1000;
    return hit;
}

static inline uint16_t *fpx(uint16_t *f, int x, int y) { return &f[x * NAT_W + NAT_W - 1 - y]; }

static inline uint16_t mix565(uint16_t a, uint16_t b, int t) {
    int ra = a >> 11, ga = (a >> 5) & 63, ba = a & 31;
    int rb = b >> 11, gb = (b >> 5) & 63, bb = b & 31;
    return ((ra + (((rb - ra) * t) >> 8)) << 11) | ((ga + (((gb - ga) * t) >> 8)) << 5) | (ba + (((bb - ba) * t) >> 8));
}

static void ring(uint16_t *f, float x, float y, float r, float w, uint16_t c, float a) {
    if (a <= 0.01f)
        return;
    float ro = r + w / 2 + 1, ri = r - w / 2 - 1;
    int y0 = fmaxf(floorf(y - ro), 0), y1 = fminf(ceilf(y + ro), LCD_H - 1);
    for (int py = y0; py <= y1; py++) {
        float dy = py - y, wo = ro * ro - dy * dy;
        if (wo <= 0)
            continue;
        wo = sqrtf(wo);
        float wi = ri > 0 && ri * ri > dy * dy ? sqrtf(ri * ri - dy * dy) : -1;
        for (int side = 0; side < 2; side++) {
            int xa, xb;
            if (wi < 0) {
                if (side)
                    break;
                xa = ceilf(x - wo), xb = floorf(x + wo);
            } else if (!side) {
                xa = ceilf(x - wo), xb = floorf(x - wi);
            } else {
                xa = ceilf(x + wi), xb = floorf(x + wo);
            }
            xa = xa < 0 ? 0 : xa, xb = xb > LCD_W - 1 ? LCD_W - 1 : xb;
            for (int px = xa; px <= xb; px++) {
                float ddx = px - x, d = fabsf(sqrtf(ddx * ddx + dy * dy) - r) - w / 2, cov = 0.5f - d;
                if (cov > 0) {
                    uint16_t *p = fpx(f, px, py);
                    *p = mix565(*p, c, (int)(fminf(cov, 1) * a * 256));
                }
            }
        }
    }
}

#define MAXSTAMP 160

typedef struct {
    float lo, hi, ilo, ihi, x, dy;
} span_t;

// union of discs per row: merged inner spans fill solid, only the edge band does per pixel coverage
static void stamps(uint16_t *f, const float (*c)[2], int n, float r, uint16_t col, float a) {
    float y0f = 1e9, y1f = -1e9;
    for (int k = 0; k < n; k++)
        y0f = fminf(y0f, c[k][1]), y1f = fmaxf(y1f, c[k][1]);
    float ro = r + 1.5f, rs = r - 2;
    int y0 = fmaxf(floorf(y0f - ro), 0), y1 = fminf(ceilf(y1f + ro), LCD_H - 1);
    static span_t sp[MAXSTAMP];
    static float sol[MAXSTAMP][2];
    int ia = a >= 0.996f ? 256 : (int)(a * 256);
    for (int y = y0; y <= y1; y++) {
        int m = 0, ns = 0;
        for (int k = 0; k < n; k++) {
            float dy = y - c[k][1];
            if (dy * dy >= ro * ro)
                continue;
            float w = sqrtf(ro * ro - dy * dy);
            span_t s = {c[k][0] - w, c[k][0] + w, 1, 0, c[k][0], dy};
            int i = m++;
            while (i > 0 && sp[i - 1].lo > s.lo)
                sp[i] = sp[i - 1], i--;
            sp[i] = s;
            if (rs > 0 && dy * dy < rs * rs) {
                float wi = sqrtf(rs * rs - dy * dy), lo = c[k][0] - wi, hi = c[k][0] + wi;
                int q = ns++;
                while (q > 0 && sol[q - 1][0] > lo)
                    sol[q][0] = sol[q - 1][0], sol[q][1] = sol[q - 1][1], q--;
                sol[q][0] = lo, sol[q][1] = hi;
            }
        }
        int nm = 0;
        for (int i = 0; i < ns; i++) {
            if (nm && sol[i][0] <= sol[nm - 1][1] + 1)
                sol[nm - 1][1] = fmaxf(sol[nm - 1][1], sol[i][1]);
            else
                sol[nm][0] = sol[i][0], sol[nm][1] = sol[i][1], nm++;
        }
        int si = 0;
        for (int i = 0; i < m;) {
            float hi = sp[i].hi;
            int j = i + 1;
            while (j < m && sp[j].lo <= hi + 1)
                hi = fmaxf(hi, sp[j].hi), j++;
            int xa = fmaxf(ceilf(sp[i].lo), 0), xb = fminf(floorf(hi), LCD_W - 1);
            for (int px = xa; px <= xb; px++) {
                while (si < nm && sol[si][1] < px)
                    si++;
                if (si < nm && px >= sol[si][0]) {
                    int e = fminf(floorf(sol[si][1]), xb);
                    uint16_t *p = fpx(f, px, y);
                    if (ia >= 256)
                        for (; px <= e; px++, p += NAT_W)
                            *p = col;
                    else
                        for (; px <= e; px++, p += NAT_W)
                            *p = mix565(*p, col, ia);
                    px--;
                    continue;
                }
                float best = 1e9;
                for (int k = i; k < j && sp[k].lo <= px; k++)
                    if (px <= sp[k].hi) {
                        float dx = px - sp[k].x;
                        best = fminf(best, sqrtf(dx * dx + sp[k].dy * sp[k].dy) - r);
                    }
                if (best < 0.5f) {
                    uint16_t *p = fpx(f, px, y);
                    *p = mix565(*p, col, (int)(fminf(0.5f - best, 1) * ia));
                }
            }
            i = j;
        }
    }
}

static void disc(uint16_t *f, float x, float y, float r, uint16_t c, float a) {
    if (a <= 0.01f || r <= 0)
        return;
    ell_t e = {x, y, r, r};
    r_ellipse(f, &e, NULL, c, a);
}

static void slider_pos(const obj_t *o, double t, float *x, float *y) {
    *x = o->x, *y = o->y;
    if (o->got < 2)
        return;
    double p = (t - o->t) / fmax(1, o->end - o->t) * o->spans;
    if (p < 0)
        p = 0;
    if (p > o->spans)
        p = o->spans;
    int sp = (int)p;
    float fr = p - sp;
    if (sp >= o->spans)
        sp = o->spans - 1, fr = 1;
    if (sp & 1)
        fr = 1 - fr;
    float k = fr * (o->got - 1);
    int i = (int)k;
    if (i >= o->got - 1)
        i = o->got - 2;
    float w = k - i;
    const int16_t *a = pool[(o->pts + i) % NPTS], *b = pool[(o->pts + i + 1) % NPTS];
    *x = o->x + (a[0] + (b[0] - a[0]) * w) / OSU_FX;
    *y = o->y + (a[1] + (b[1] - a[1]) * w) / OSU_FX;
}

static void slider_body(uint16_t *f, const obj_t *o, float r, uint16_t edge, uint16_t fill, float a) {
    static float c[MAXSTAMP][2];
    float step = fmaxf(r * 0.4f / K, 1), acc = step, lx = o->x, ly = o->y;
    int n = 0;
    int stride = o->got / MAXSTAMP + 1;
    for (int i = 0; i < o->got && n < MAXSTAMP; i++) {
        float px = o->x + pool[(o->pts + i) % NPTS][0] / (float)OSU_FX;
        float py = o->y + pool[(o->pts + i) % NPTS][1] / (float)OSU_FX;
        acc += hypotf(px - lx, py - ly);
        lx = px, ly = py;
        if ((acc < step * stride && i != o->got - 1))
            continue;
        acc = 0;
        c[n][0] = sx(px), c[n][1] = sy(py), n++;
    }
    if (!n)
        c[n][0] = sx(o->x), c[n][1] = sy(o->y), n++;
    // rows want spans in x order, presorting keeps the per row insertion sort near linear
    for (int gap = n / 2; gap > 0; gap /= 2)
        for (int i = gap; i < n; i++)
            for (int k = i; k >= gap && c[k - gap][0] > c[k][0]; k -= gap) {
                float tx = c[k][0], ty = c[k][1];
                c[k][0] = c[k - gap][0], c[k][1] = c[k - gap][1], c[k - gap][0] = tx, c[k - gap][1] = ty;
            }
    stamps(f, c, n, r, edge, a);
    stamps(f, c, n, r - 1.6f, fill, a);
}

static void cross(uint16_t *f, float x, float y, float s, uint16_t c, float a) {
    poly_t l = {.n = 2, .hw = 1.1f};
    for (int i = 0; i < 2; i++) {
        float d = i ? -s : s;
        l.p[0][0] = x - s, l.p[0][1] = y - d, l.p[1][0] = x + s, l.p[1][1] = y + d;
        r_stroke(f, &l, c, a);
    }
}


void osu_draw(uint16_t *f) {
    if (cur.n) {
        float k = 1.f / cur.n;
        cur.x = cur.sx * k, cur.y = cur.sy * k, cur.u = cur.su * k, cur.v = cur.sv * k;
        cur.sx = cur.sy = cur.su = cur.sv = 0, cur.n = 0;
    }
    if (!osu_active() || m.scene != OS_PLAY || !clk.std || prompt_view()->kind)
        return;
    fit_colours();
    double t = song_ms();
    float r = m.radius / 16.f * K;
    obj_t *order[NOBJ];
    int n = 0;
    for (int i = 0; i < NOBJ; i++) {
        obj_t *o = &objs[i];
        if (o->idx < 0 || o->kind == OK_SPINNER)
            continue;
        if (t < o->t - m.preempt || t > o->end + FADE_OUT + (o->res ? 0 : m.w50))
            continue;
        order[n++] = o;
    }
    // later objects go underneath, like lazer
    for (int i = 1; i < n; i++)
        for (int k = i; k > 0 && order[k]->idx > order[k - 1]->idx; k--) {
            obj_t *s = order[k];
            order[k] = order[k - 1], order[k - 1] = s;
        }
    for (int i = 0; i < n; i++) {
        obj_t *o = order[i];
        uint16_t c = cols[o->col & 7];
        float a = fminf(1, (t - (o->t - m.preempt)) / fmaxf(m.fadein, 1));
        double gone = o->kind == OK_SLIDER ? o->end : o->res ? o->res_at : o->t + m.w50;
        if (o->kind != OK_SLIDER && o->res)
            gone = fmin(gone, o->t + m.w50);
        if (t > gone)
            a *= fmaxf(0, 1 - (t - gone) / FADE_OUT);
        if (a <= 0.01f)
            continue;
        if (o->kind == OK_SLIDER) {
            slider_body(f, o, r, r_mix(c, pal[K_SHINE], 0.55f), r_mix(c, pal[K_BG], 0.55f), a);
            if (t >= o->t && t <= o->end) {
                float bx, by;
                slider_pos(o, t, &bx, &by);
                disc(f, sx(bx), sy(by), r * 0.8f, c, a);
                ring(f, sx(bx), sy(by), r * 1.25f, 1.2f, pal[K_SHINE], a * 0.8f);
                continue;
            }
            if (t > o->t)
                continue;
        } else if (o->res && t > o->res_at) {
            continue;
        }
        disc(f, sx(o->x), sy(o->y), r, r_mix(c, pal[K_SHINE], 0.55f), a);
        disc(f, sx(o->x), sy(o->y), r - 1.6f, c, a);
    }
    for (int i = 0; i < NBURST; i++) {
        burst_t *b = &bursts[i];
        if (!b->type)
            continue;
        b->age += 1 / 58.8f;
        float life = b->type == OE_MISS || b->type == OE_BREAK ? 0.6f : 0.35f;
        if (b->age > life) {
            b->type = 0;
            continue;
        }
        float k = b->age / life, x = sx(b->x), y = sy(b->y);
        if (b->type == OE_MISS || b->type == OE_BREAK)
            cross(f, x, y, r * 0.55f, pal[K_NOSE], 1 - k * k);
        else {
            float g = b->type == OE_300 ? 1 : b->type == OE_100 ? 0.75f : 0.55f;
            uint16_t c = b->type == OE_300 ? cols[b->col & 7] : b->type == OE_100 ? pal[K_LEAF] : pal[K_YELLOW];
            ring(f, x, y, r * g * (1 + 0.6f * sqrtf(k)), 1.6f * (1 - k) + 0.4f, c, 1 - k);
        }
    }
    if (cursor_live())
        ring(f, sx(cur.x), sy(cur.y), 3.2f, 1.2f, pal[K_SHINE], 0.85f);
}
