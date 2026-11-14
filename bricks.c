#include <math.h>
#include <string.h>

#include "gfx.h"
#include "pico/rand.h"
#include "pico/stdlib.h"
#include "scene.h"

#define BG 0x0010
#define FG 0xFFFF
#define R 6
#define SPEED 3.6f

#define COLS 12
#define ROWS 9
#define CELL_W 20
#define CELL_H 15
#define BW 18
#define BH 13
#define RING 2
#define RING_CELLS (COLS * ROWS - (COLS - 2 * RING) * (ROWS - 2 * RING))
#define SPAWN_US 500000
#define TC 9
#define TR 7

typedef struct {
    uint8_t hp;
    bool ring;
    uint16_t color, light, dark, crack;
    uint32_t seed;
    uint64_t mask;
} brick_t;

static brick_t bricks[ROWS][COLS];
static float bx, by, vx, vy;

static uint16_t hsv565(float h, float s, float v) {
    float c = v * s, hp = h / 60.f, x = c * (1.f - fabsf(fmodf(hp, 2.f) - 1.f)), m = v - c;
    float r = 0, g = 0, b = 0;
    if (hp < 1) r = c, g = x;
    else if (hp < 2) r = x, g = c;
    else if (hp < 3) g = c, b = x;
    else if (hp < 4) g = x, b = c;
    else if (hp < 5) r = x, b = c;
    else r = c, b = x;
    return ((int)((r + m) * 31) << 11) | ((int)((g + m) * 63) << 5) | (int)((b + m) * 31);
}

static uint16_t mix(uint16_t a, uint16_t b, float t) {
    int ra = a >> 11, ga = (a >> 5) & 63, ba = a & 31;
    int rb = b >> 11, gb = (b >> 5) & 63, bb = b & 31;
    return ((int)(ra + (rb - ra) * t) << 11) | ((int)(ga + (gb - ga) * t) << 5) | (int)(ba + (bb - ba) * t);
}

static uint16_t texel(const brick_t *b, int i) {
    uint32_t h = b->seed ^ (i * 0x9E3779B9u);
    h ^= h >> 16;
    h *= 0x7FEB352Du;
    h ^= h >> 15;
    h %= 20;
    return h < 12 ? b->color : h < 17 ? b->light : b->dark;
}

static void grow(brick_t *b, int c0, int r0, int n) {
    static const int8_t dir[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {1, 1}, {1, -1}, {-1, 1}, {-1, -1}};
    int tc[16] = {c0}, tr[16] = {r0}, nt = 1;
    uint32_t s = get_rand_32() | 1;
    b->mask |= 1ull << (r0 * TC + c0);
    for (int k = 0; k < n; k++) {
        int i = xs(&s) % nt, c = tc[i], r = tr[i];
        int d0 = (c - c0) * (c - c0) + (r - r0) * (r - r0);
        for (int tries = 0; tries < 6; tries++) {
            const int8_t *d = dir[xs(&s) % 8];
            int nc = c + d[0], nr = r + d[1];
            if (nc < 0 || nc >= TC || nr < 0 || nr >= TR)
                continue;
            if ((nc - c0) * (nc - c0) + (nr - r0) * (nr - r0) < d0)
                continue;
            b->mask |= 1ull << (nr * TC + nc);
            if (xs(&s) % 4 == 0 && nt < 16)
                i = nt++;
            tc[i] = nc;
            tr[i] = nr;
            break;
        }
    }
}

static void brick_rect(int r, int c, int *x, int *y) {
    *x = c * CELL_W + 1;
    *y = r * CELL_H + 1;
}

static bool ball_near(int r, int c, int pad) {
    int x, y;
    brick_rect(r, c, &x, &y);
    return bx > x - pad && bx < x + BW + pad && by > y - pad && by < y + BH + pad;
}

static void spawn(int r, int c) {
    bricks[r][c].hp = 3;
    bricks[r][c].mask = 0;
    bricks[r][c].seed = get_rand_32();
}

static void init_bricks(void) {
    for (int r = 0; r < ROWS; r++)
        for (int c = 0; c < COLS; c++) {
            brick_t *b = &bricks[r][c];
            b->ring = c < RING || c >= COLS - RING || r < RING || r >= ROWS - RING;
            if (!b->ring)
                continue;
            float cx = c * CELL_W + CELL_W / 2.f - LCD_W / 2.f;
            float cy = r * CELL_H + CELL_H / 2.f - LCD_H / 2.f;
            float h = atan2f(cy, cx) * 180.f / (float)M_PI + 180.f;
            b->color = hsv565(h >= 360.f ? 0.f : h, 0.8f, 1.f);
            b->light = mix(b->color, 0xFFFF, 0.25f);
            b->dark = mix(b->color, 0x0000, 0.15f);
            b->crack = mix(b->color, 0x0000, 0.75f);
            if (get_rand_32() & 1)
                spawn(r, c);
        }
}

static void init_ball(void) {
    bx = LCD_W / 2.f;
    by = LCD_H / 2.f;
    float a = (15.f + (get_rand_32() % 6001) / 100.f) * (float)M_PI / 180.f;
    uint32_t q = get_rand_32();
    vx = SPEED * cosf(a) * (q & 1 ? -1.f : 1.f);
    vy = SPEED * sinf(a) * (q & 2 ? -1.f : 1.f);
}

static void maybe_spawn(void) {
    static uint64_t last;
    uint64_t now = time_us_64();
    if (now - last < SPAWN_US)
        return;

    int empty[RING_CELLS], n = 0, alive = 0;
    for (int r = 0; r < ROWS; r++)
        for (int c = 0; c < COLS; c++) {
            if (!bricks[r][c].ring)
                continue;
            if (bricks[r][c].hp)
                alive++;
            else if (!ball_near(r, c, R + 2))
                empty[n++] = r * COLS + c;
        }
    if (alive >= RING_CELLS / 2 || !n)
        return;

    int i = empty[get_rand_32() % n];
    spawn(i / COLS, i % COLS);
    last = now;
}

static void collide(void) {
    int hr = -1, hc = -1;
    float best = 0, hx = 0, hy = 0;
    for (int r = 0; r < ROWS; r++)
        for (int c = 0; c < COLS; c++) {
            if (!bricks[r][c].hp)
                continue;
            int x, y;
            brick_rect(r, c, &x, &y);
            float qx = fminf(fmaxf(bx, x), x + BW), qy = fminf(fmaxf(by, y), y + BH);
            float d2 = (bx - qx) * (bx - qx) + (by - qy) * (by - qy);
            if (d2 < R * R && R * R - d2 > best) {
                best = R * R - d2;
                hr = r, hc = c;
                hx = qx - x, hy = qy - y;
            }
        }
    if (hr < 0)
        return;

    int x, y;
    brick_rect(hr, hc, &x, &y);
    float rcx = x + BW / 2.f, rcy = y + BH / 2.f;
    float ox = R + BW / 2.f - fabsf(bx - rcx), oy = R + BH / 2.f - fabsf(by - rcy);
    if (ox < oy) {
        bx += bx < rcx ? -ox : ox;
        vx = bx < rcx ? -fabsf(vx) : fabsf(vx);
    } else {
        by += by < rcy ? -oy : oy;
        vy = by < rcy ? -fabsf(vy) : fabsf(vy);
    }
    brick_t *b = &bricks[hr][hc];
    if (--b->hp) {
        int tc = hx / 2, tr = hy / 2;
        grow(b, tc < TC ? tc : TC - 1, tr < TR ? tr : TR - 1, b->hp == 2 ? 7 : 11);
    }
}

static void step(void) {
    bx += vx;
    by += vy;
    if (bx - R < 0 || bx + R > LCD_W - 1) {
        bx = bx - R < 0 ? R : LCD_W - 1 - R;
        vx = -vx;
    }
    if (by - R < 0 || by + R > LCD_H - 1) {
        by = by - R < 0 ? R : LCD_H - 1 - R;
        vy = -vy;
    }
    collide();
    maybe_spawn();
}

static void draw(uint16_t *f) {
    for (int i = 0; i < NAT_W * NAT_H; i++)
        f[i] = BG;

    for (int r = 0; r < ROWS; r++)
        for (int c = 0; c < COLS; c++) {
            brick_t *b = &bricks[r][c];
            if (!b->hp)
                continue;
            int x, y;
            brick_rect(r, c, &x, &y);
            for (int tr = 0; tr < TR; tr++)
                for (int tc = 0; tc < TC; tc++) {
                    int i = tr * TC + tc;
                    uint16_t col = b->mask >> i & 1 ? b->crack : texel(b, i);
                    fill_rect(f, x + tc * 2, y + tr * 2, 2, tr == TR - 1 ? BH - 2 * (TR - 1) : 2, col);
                }
        }

    int cx = lroundf(bx), cy = lroundf(by);
    for (int dx = -R; dx <= R; dx++) {
        int h = R;
        while (h * h + dx * dx > R * R)
            h--;
        for (int y = cy - h; y <= cy + h; y++)
            put(f, cx + dx, y, FG);
    }
}

static void init(void) {
    memset(bricks, 0, sizeof bricks);
    init_bricks();
    init_ball();
}

const scene_t bricks_scene = {init, step, draw};
