#include <math.h>

#include "lcd.h"
#include "pico/rand.h"
#include "pico/stdlib.h"

#define BG 0x0010
#define FG 0xFFFF
#define R 6
#define SPEED 3.6f
#define SYNC_LINE 280

#define COLS 12
#define ROWS 9
#define CELL_W 20
#define CELL_H 15
#define BW 18
#define BH 13
#define RING 2
#define RING_CELLS (COLS * ROWS - (COLS - 2 * RING) * (ROWS - 2 * RING))
#define SPAWN_US 500000

typedef struct {
    uint8_t hp;
    bool ring;
    uint16_t color, crack;
    uint32_t seed;
} brick_t;

static uint16_t fb[2][NAT_W * NAT_H];
static brick_t bricks[ROWS][COLS];
static float bx, by, vx, vy;

static inline void put(uint16_t *f, int x, int y, uint16_t c) {
    if ((unsigned)x < LCD_W && (unsigned)y < LCD_H)
        f[x * NAT_W + NAT_W - 1 - y] = c;
}

static void fill_rect(uint16_t *f, int x0, int y0, int w, int h, uint16_t c) {
    for (int x = x0; x < x0 + w; x++) {
        uint16_t *row = f + x * NAT_W + NAT_W - 1;
        for (int y = y0; y < y0 + h; y++)
            row[-y] = c;
    }
}

static uint32_t xs(uint32_t *s) {
    *s ^= *s << 13;
    *s ^= *s >> 17;
    *s ^= *s << 5;
    return *s;
}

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

static uint16_t darken(uint16_t c) {
    return (((c >> 11) / 4) << 11) | ((((c >> 5) & 63) / 4) << 5) | ((c & 31) / 4);
}

static void crack(uint16_t *f, int x0, int y0, uint32_t seed, uint16_t c) {
    uint32_t s = seed | 1;
    if (xs(&s) & 1) {
        int y = 2 + xs(&s) % (BH - 4);
        for (int x = 0; x < BW; x++) {
            put(f, x0 + x, y0 + y, c);
            y += (int)(xs(&s) % 3) - 1;
            y = y < 0 ? 0 : y >= BH ? BH - 1 : y;
            put(f, x0 + x, y0 + y, c);
        }
    } else {
        int x = 2 + xs(&s) % (BW - 4);
        for (int y = 0; y < BH; y++) {
            put(f, x0 + x, y0 + y, c);
            x += (int)(xs(&s) % 3) - 1;
            x = x < 0 ? 0 : x >= BW ? BW - 1 : x;
            put(f, x0 + x, y0 + y, c);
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
            b->crack = darken(b->color);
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
    float best = 0;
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
    bricks[hr][hc].hp--;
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
            fill_rect(f, x, y, BW, BH, b->color);
            if (b->hp <= 2)
                crack(f, x, y, b->seed, b->crack);
            if (b->hp == 1)
                crack(f, x, y, b->seed * 2654435761u, b->crack);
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

int main(void) {
    stdio_init_all();
    lcd_init();
    lcd_backlight(90);

    init_bricks();
    init_ball();

    int back = 0;
    while (true) {
        draw(fb[back]);
        lcd_sync(SYNC_LINE);
        lcd_push(fb[back]);
        back ^= 1;
        step();
    }
}
