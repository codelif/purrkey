#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gfx.h"
#include "pico/rand.h"
#include "scene.h"

#define WHITE 0xFFFF
#define BLACK 0x0000
#define YELLOW 0xFFE0

#define BR 3
#define BAT_T 9
#define BAT_L 30
#define HOME_X 12
#define REACH (BAT_L / 2.f + BR)
#define BASE_SPEED 3.2f
#define VMAX 6.f
#define NSPARK 192
#define NRING 8
#define NTRAIL 10

typedef struct {
    uint16_t bg, ink, acc, faint, eye;
} pal_t;

static const pal_t day = {WHITE, BLACK, YELLOW, 0xD69A, YELLOW};
static const pal_t night = {BLACK, YELLOW, WHITE, 0x4200, BLACK};

typedef struct {
    float a, b, t, dur;
} tween_t;

typedef struct {
    int side, phase;
    float y, delay, target;
    tween_t mv;
    float pt, pd[3];
    float angle, lunge, amax, lmax, power, aura, shock;
    bool smash, armed;
} bat_t;

typedef struct {
    float x, y, vx, vy, life, max;
} spark_t;

typedef struct {
    float x, y, t, dur, rmax, w;
} ring_t;

static uint32_t rng;
static const pal_t *pal;
static int ox, oy;

static bat_t bats[2];
static struct {
    float x, y, vx, vy;
    bool live;
} ball;
static float trail[NTRAIL][2];
static int trail_head;
static spark_t sparks[NSPARK];
static ring_t rings[NRING];
static int score[2], serve_dir;
static float pop[2];
static float ts, shake, serve;
static int slow_f, impact;
static float impact_x, impact_y;

static float rnd(void) { return (xs(&rng) >> 8) * (1.f / 16777216.f); }
static float rsym(void) { return rnd() * 2.f - 1.f; }
static float clampf(float v, float a, float b) { return v < a ? a : v > b ? b : v; }

static float ease_io(float p) { return p < .5f ? 4 * p * p * p : 1 - powf(-2 * p + 2, 3) / 2; }
static float ease_out(float p) {
    float q = 1 - p;
    return 1 - q * q * q;
}
static float ease_back(float p) {
    const float c1 = 1.70158f, c3 = c1 + 1;
    float q = p - 1;
    return 1 + c3 * q * q * q + c1 * q * q;
}

static void tw_start(tween_t *w, float from, float to, float dur) { *w = (tween_t){from, to, 0, dur}; }

static float tw_step(tween_t *w, float dt) {
    w->t += dt;
    float p = w->dur > 0 ? fminf(w->t / w->dur, 1.f) : 1.f;
    return w->a + (w->b - w->a) * ease_io(p);
}

static uint16_t mix(uint16_t a, uint16_t b, float t) {
    int ra = a >> 11, ga = (a >> 5) & 63, ba = a & 31;
    int rb = b >> 11, gb = (b >> 5) & 63, bb = b & 31;
    return ((int)(ra + (rb - ra) * t) << 11) | ((int)(ga + (gb - ga) * t) << 5) | (int)(ba + (bb - ba) * t);
}

static inline void px(uint16_t *f, int x, int y, uint16_t c) { put(f, x + ox, y + oy, c); }

static void rect(uint16_t *f, int x, int y, int w, int h, uint16_t c) { fill_rect(f, x + ox, y + oy, w, h, c); }

static void line(uint16_t *f, int x0, int y0, int x1, int y1, uint16_t c) {
    int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1, dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1, e = dx + dy;
    for (int n = 0; n < 600; n++) {
        px(f, x0, y0, c);
        if (x0 == x1 && y0 == y1)
            break;
        int e2 = 2 * e;
        if (e2 >= dy) {
            e += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            e += dx;
            y0 += sy;
        }
    }
}

static void disc(uint16_t *f, float cx, float cy, float r, uint16_t c) {
    for (int y = floorf(cy - r); y <= ceilf(cy + r); y++)
        for (int x = floorf(cx - r); x <= ceilf(cx + r); x++) {
            float dx = x - cx, dy = y - cy;
            if (dx * dx + dy * dy <= r * r)
                px(f, x, y, c);
        }
}

static void annulus(uint16_t *f, float cx, float cy, float r, float w, uint16_t c) {
    float ri = fmaxf(r - w, 0), ro2 = r * r, ri2 = ri * ri;
    int x0 = fmaxf(floorf(cx - r), -ox), x1 = fminf(ceilf(cx + r), LCD_W - 1 - ox);
    int y0 = fmaxf(floorf(cy - r), -oy), y1 = fminf(ceilf(cy + r), LCD_H - 1 - oy);
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) {
            float dx = x - cx, dy = y - cy, d2 = dx * dx + dy * dy;
            if (d2 <= ro2 && d2 >= ri2)
                px(f, x, y, c);
        }
}

static const uint8_t seg[10] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};

static void digit(uint16_t *f, float cx, float cy, int d, float s, uint16_t c) {
    int w = 22 * s, h = 44 * s, t = 6 * s;
    int x = cx - w / 2, y = cy - h / 2;
    uint8_t m = seg[d];
    if (m & 0x01) rect(f, x, y, w, t, c);
    if (m & 0x02) rect(f, x + w - t, y, t, h / 2, c);
    if (m & 0x04) rect(f, x + w - t, y + h / 2, t, h / 2, c);
    if (m & 0x08) rect(f, x, y + h - t, w, t, c);
    if (m & 0x10) rect(f, x, y + h / 2, t, h / 2, c);
    if (m & 0x20) rect(f, x, y, t, h / 2, c);
    if (m & 0x40) rect(f, x, y + h / 2 - t / 2, w, t, c);
}

static void number(uint16_t *f, float cx, float cy, int n, float s, uint16_t c) {
    if (n < 10) {
        digit(f, cx, cy, n, s, c);
        return;
    }
    float step = 30 * s;
    digit(f, cx - step / 2, cy, n / 10, s, c);
    digit(f, cx + step / 2, cy, n % 10, s, c);
}

static float bat_cx(const bat_t *b) { return b->side < 0 ? HOME_X + b->lunge : LCD_W - 1 - HOME_X - b->lunge; }

static float plane_x(const bat_t *b) {
    float l = b->lmax * 0.85f;
    return b->side < 0 ? HOME_X + BAT_T / 2.f + l + BR : LCD_W - 1 - HOME_X - BAT_T / 2.f - l - BR;
}

static float predict(float tx) {
    float t = (tx - ball.x) / ball.vx, L = LCD_H - 1 - 2 * BR;
    float m = fmodf(ball.y + ball.vy * t - BR, 2 * L);
    if (m < 0)
        m += 2 * L;
    if (m > L)
        m = 2 * L - m;
    return m + BR;
}

static void burst(float x, float y, float dx, float dy, float spread, int n, float vmin, float vmax) {
    float base = atan2f(dy, dx);
    for (int i = 0, k = 0; i < NSPARK && k < n; i++) {
        if (sparks[i].life > 0)
            continue;
        float a = base + rsym() * spread, v = vmin + rnd() * (vmax - vmin);
        float life = 12 + rnd() * 26;
        sparks[i] = (spark_t){x, y, cosf(a) * v, sinf(a) * v, life, life};
        k++;
    }
}

static void ring(float x, float y, float rmax, float w, float dur) {
    for (int i = 0; i < NRING; i++)
        if (rings[i].t >= rings[i].dur) {
            rings[i] = (ring_t){x, y, 0, dur, rmax, w};
            return;
        }
}

static void arm(bat_t *b) {
    b->armed = true;
    b->smash = rnd() < 0.2f;
    b->power = b->smash ? 2.3f : 0.85f + rnd() * 0.5f;
    b->amax = b->smash ? 1.1f : 0.6f;
    b->lmax = b->smash ? 10.f : 5.f;
    float sp = hypotf(ball.vx, ball.vy);
    float y = predict(plane_x(b)) + rsym() * (2.f + 2.6f * sp);
    b->target = clampf(y, BAT_L / 2.f, LCD_H - 1 - BAT_L / 2.f);
    b->delay = 3 + rnd() * 8 + (sp > 6 ? 10 : 0);
}

static void bat_step(bat_t *b, float dt) {
    bool toward = ball.live && (ball.vx < 0) == (b->side < 0);
    if (!toward)
        b->armed = false;
    else if (!b->armed)
        arm(b);

    if (b->armed && b->delay > 0) {
        b->delay -= dt;
        if (b->delay <= 0)
            tw_start(&b->mv, b->y, b->target, fmaxf(3 * fabsf(b->target - b->y) / VMAX, 8));
    }
    b->y = tw_step(&b->mv, dt);

    if (b->armed && b->phase == 0 && toward) {
        float t = (plane_x(b) - ball.x) / ball.vx;
        float w = b->smash ? 16 : 9, s = 6, need = w + s / 2;
        if (t >= 0 && t <= need) {
            float k = fmaxf(t / need, 0.3f);
            b->pd[0] = w * k;
            b->pd[1] = s * k;
            b->pd[2] = 18;
            b->phase = 1;
            b->pt = 0;
        }
    }

    if (b->phase) {
        b->pt += dt;
        while (b->phase && b->pt >= b->pd[b->phase - 1]) {
            b->pt -= b->pd[b->phase - 1];
            b->phase = b->phase == 3 ? 0 : b->phase + 1;
            if (b->phase == 2 && b->smash)
                slow_f = 0;
        }
    }

    float p = b->phase ? clampf(b->pt / b->pd[b->phase - 1], 0, 1) : 0;
    switch (b->phase) {
    case 0:
        b->angle = 0;
        b->lunge = 0;
        break;
    case 1:
        b->angle = -b->amax * ease_out(p);
        b->lunge = -2 * ease_out(p);
        break;
    case 2:
        b->angle = -b->amax + 1.7f * b->amax * ease_io(p);
        b->lunge = -2 + (b->lmax + 2) * ease_out(p);
        break;
    case 3:
        b->angle = 0.7f * b->amax * (1 - ease_back(p));
        b->lunge = b->lmax * (1 - ease_out(p));
        break;
    }

    float aura = 0;
    if (b->armed && b->smash)
        aura = b->phase == 1 ? 2 + 5 * p : b->phase == 0 ? 1.5f : 0;
    else if (b->phase == 1)
        aura = 2 * p;
    b->aura += (aura - b->aura) * fminf(0.3f * dt, 1);
    if (b->shock > 0)
        b->shock -= dt;
}

static void hit(bat_t *b, float x, float y) {
    float off = clampf((y - b->y) / REACH, -1, 1);
    float th = off * 0.8f + rsym() * 0.15f, sp = BASE_SPEED * b->power;
    ball.x = x;
    ball.y = y;
    ball.vx = -b->side * sp * cosf(th);
    ball.vy = sp * sinf(th);

    float fx = x + b->side * BR;
    burst(fx, y, -b->side, 0, b->smash ? 1.3f : 0.9f, b->smash ? 56 : 16, 1, b->smash ? 9 : 5);
    ring(fx, y, b->smash ? 80 : 26, b->smash ? 7 : 3, b->smash ? 18 : 12);
    shake = fmaxf(shake, b->smash ? 7 : 2.5f);
    if (b->smash) {
        impact = 4;
        impact_x = fx;
        impact_y = y;
    }
    tw_start(&b->mv, b->y, LCD_H / 2.f + rsym() * 12, 40);
}

static void point(int who) {
    score[who] = (score[who] + 1) % 100;
    pop[who] = 0;
    bats[1 - who].shock = 60;
    serve_dir = bats[1 - who].side;

    float ex = ball.x < 0 ? 0 : LCD_W - 1;
    burst(ex, ball.y, ball.x < 0 ? 1 : -1, 0, 1.2f, 30, 1, 6);
    ring(ex, ball.y, 50, 5, 16);
    shake = fmaxf(shake, 5);

    ball.live = false;
    serve = 70;
    for (int i = 0; i < 2; i++) {
        bats[i].armed = false;
        tw_start(&bats[i].mv, bats[i].y, LCD_H / 2.f, 45);
    }
}

static void do_serve(void) {
    ball.live = true;
    ball.x = LCD_W / 2.f;
    ball.y = LCD_H / 2.f + rsym() * 30;
    float th = rsym() * 0.5f;
    ball.vx = serve_dir * BASE_SPEED * cosf(th);
    ball.vy = BASE_SPEED * sinf(th);
    for (int i = 0; i < NTRAIL; i++) {
        trail[i][0] = ball.x;
        trail[i][1] = ball.y;
    }
    ring(ball.x, ball.y, 20, 3, 14);
}

static void ball_step(float dt) {
    if (!ball.live) {
        serve -= dt;
        if (serve <= 0)
            do_serve();
        return;
    }

    float x0 = ball.x, y0 = ball.y;
    ball.x += ball.vx * dt;
    ball.y += ball.vy * dt;

    float lo = BR, hi = LCD_H - 1 - BR;
    if (ball.y < lo || ball.y > hi) {
        float w = ball.y < lo ? lo : hi;
        ball.y = 2 * w - ball.y;
        ball.vy = -ball.vy;
        burst(ball.x, w == lo ? 0 : LCD_H - 1, ball.vx, ball.vy, 0.9f, 5, 0.8f, 2.5f);
    }

    for (int i = 0; i < 2; i++) {
        bat_t *b = &bats[i];
        float pl = plane_x(b);
        bool crossed = b->side < 0 ? x0 > pl && ball.x <= pl : x0 < pl && ball.x >= pl;
        if (!crossed)
            continue;
        float yc = clampf(y0 + (ball.y - y0) * (pl - x0) / (ball.x - x0), lo, hi);
        if (fabsf(yc - b->y) <= REACH)
            hit(b, pl, yc);
        else
            b->shock = 45;
        break;
    }

    if (ball.x < -12 || ball.x > LCD_W + 11)
        point(ball.x < 0 ? 1 : 0);
}

static void init(void) {
    rng = get_rand_32() | 1;
    memset(sparks, 0, sizeof sparks);
    memset(rings, 0, sizeof rings);
    memset(bats, 0, sizeof bats);
    for (int i = 0; i < 2; i++) {
        bats[i].side = i ? 1 : -1;
        bats[i].y = LCD_H / 2.f;
        bats[i].lmax = 5;
        tw_start(&bats[i].mv, bats[i].y, bats[i].y, 0);
        score[i] = 0;
        pop[i] = 99;
    }
    ball.live = false;
    serve = 30;
    serve_dir = rnd() < .5f ? -1 : 1;
    ts = 1;
    shake = 0;
    slow_f = -1;
    impact = 0;
}

static void step(void) {
    ts = 1;
    if (slow_f >= 0) {
        int f = slow_f++;
        float e;
        if (f < 6)
            e = ease_out(f / 6.f);
        else if (f < 51)
            e = 1;
        else if (f < 86)
            e = 1 - ease_io((f - 51) / 35.f);
        else {
            e = 0;
            slow_f = -1;
        }
        ts = 1 - 0.8f * e;
    }
    if (impact > 0)
        impact--;
    shake *= 0.86f;

    for (int i = 0; i < 2; i++)
        bat_step(&bats[i], ts);
    ball_step(ts);

    trail[trail_head][0] = ball.x;
    trail[trail_head][1] = ball.y;
    trail_head = (trail_head + 1) % NTRAIL;

    float fr = powf(0.9f, ts);
    for (int i = 0; i < NSPARK; i++) {
        spark_t *s = &sparks[i];
        if (s->life <= 0)
            continue;
        s->x += s->vx * ts;
        s->y += s->vy * ts;
        s->vx *= fr;
        s->vy *= fr;
        s->life -= ts;
    }
    for (int i = 0; i < NRING; i++)
        rings[i].t += ts;
    for (int i = 0; i < 2; i++)
        pop[i] += ts;
}

static void draw_bat(uint16_t *f, const bat_t *b) {
    float cx = bat_cx(b), cy = b->y, a = b->angle * -b->side;
    float ca = cosf(a), sa = sinf(a), hw = BAT_T / 2.f, hh = BAT_L / 2.f;
    float open = b->shock > 0 ? 3.f : b->armed && b->smash ? 0.8f : 1.6f;
    float pr = b->shock > 0 ? 0.7f : 1.1f;
    float look = clampf((ball.y - cy) / 25.f, -1, 1) * 1.2f;
    int ext = hh + b->aura + 2;

    for (int y = cy - ext; y <= cy + ext; y++)
        for (int x = cx - ext; x <= cx + ext; x++) {
            float dx = x - cx, dy = y - cy;
            float u = (ca * dx + sa * dy) * -b->side, v = -sa * dx + ca * dy;
            float qx = fabsf(u) - hw, qy = fabsf(v) - hh;
            float d = qx > 0 || qy > 0 ? hypotf(fmaxf(qx, 0), fmaxf(qy, 0)) : fmaxf(qx, qy);
            if (d <= 0) {
                uint16_t c = pal->ink;
                for (int e = -1; e <= 1; e += 2) {
                    float ev = v - e * 7, eu = u - 0.5f + 0.45f * e * ev;
                    if (ev * ev / (2.6f * 2.6f) + eu * eu / (open * open) <= 1) {
                        c = pal->eye;
                        float pv = ev - look, pu = eu - 0.4f;
                        if (pv * pv + pu * pu <= pr * pr)
                            c = pal->ink;
                    }
                }
                px(f, x, y, c);
            } else if (d < b->aura && (xs(&rng) & 255) < 255 * (1 - d / b->aura)) {
                px(f, x, y, rng & 0x700 ? pal->acc : pal->ink);
            }
        }
}

static void draw(uint16_t *f) {
    pal = impact > 0 ? &night : &day;
    ox = lroundf(rsym() * shake);
    oy = lroundf(rsym() * shake);
    clear(f, pal->bg);

    for (int i = 0; i < 2; i++) {
        float p = fminf(pop[i] / 30.f, 1), s = 1 + 0.7f * (1 - ease_back(p));
        number(f, i ? LCD_W * 0.75f : LCD_W * 0.25f, LCD_H / 2.f, score[i], s, pal->faint);
    }
    for (int y = 0; y < LCD_H; y += 9)
        rect(f, LCD_W / 2 - 1, y, 2, 5, pal->faint);

    if (impact > 0)
        for (int i = 0; i < 28; i++) {
            float a = i * 6.2831853f / 28 + rsym() * 0.1f, r0 = 10 + rnd() * 20;
            line(f, impact_x + cosf(a) * r0, impact_y + sinf(a) * r0, impact_x + cosf(a) * 300,
                 impact_y + sinf(a) * 300, pal->ink);
        }

    for (int i = 0; i < NRING; i++) {
        ring_t *r = &rings[i];
        if (r->t >= r->dur)
            continue;
        float p = r->t / r->dur;
        annulus(f, r->x, r->y, r->rmax * ease_out(p), r->w * (1 - p) + 1, pal->ink);
    }

    if (ball.live) {
        for (int k = NTRAIL - 1; k >= 1; k--) {
            int i = (trail_head - 1 - k + 2 * NTRAIL) % NTRAIL;
            float t = (float)k / NTRAIL;
            disc(f, trail[i][0], trail[i][1], BR * (1 - t * 0.7f), mix(pal->ink, pal->bg, 0.35f + 0.6f * t));
        }

        float sp = hypotf(ball.vx, ball.vy);
        if (sp > 4.8f) {
            float ux = ball.vx / sp, uy = ball.vy / sp;
            for (int i = 0; i < 7; i++) {
                float o = rsym() * 9, d0 = 5 + rnd() * 6, len = sp * (3 + rnd() * 5);
                float bx = ball.x - ux * d0 - uy * o, by = ball.y - uy * d0 + ux * o;
                line(f, bx, by, bx - ux * len, by - uy * len, pal->ink);
            }
        }

        disc(f, ball.x, ball.y, BR, pal->ink);
    }

    for (int i = 0; i < 2; i++)
        draw_bat(f, &bats[i]);

    for (int i = 0; i < NSPARK; i++) {
        spark_t *s = &sparks[i];
        if (s->life <= 0)
            continue;
        int x0 = lroundf(s->x), y0 = lroundf(s->y);
        int x1 = lroundf(s->x - s->vx * 1.6f), y1 = lroundf(s->y - s->vy * 1.6f);
        if (s->life / s->max > 0.35f) {
            line(f, x0 + 1, y0 + 1, x1 + 1, y1 + 1, pal->ink);
            line(f, x0, y0, x1, y1, pal->acc);
        } else {
            px(f, x0, y0, pal->ink);
        }
    }
}

const scene_t pong_scene = {init, step, draw};
