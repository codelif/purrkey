#include "gfx.h"
#include "scene.h"

#define BG 0x0010
#define FG 0xFFFF
#define R 24

static int cx, cy, vx, vy;

static void init(void) {
    cx = LCD_W / 2;
    cy = LCD_H / 2;
    vx = 3;
    vy = 2;
}

static void step(void) {
    cx += vx;
    cy += vy;
    if (cx - R < 0 || cx + R >= LCD_W) {
        cx = cx - R < 0 ? R : LCD_W - 1 - R;
        vx = -vx;
    }
    if (cy - R < 0 || cy + R >= LCD_H) {
        cy = cy - R < 0 ? R : LCD_H - 1 - R;
        vy = -vy;
    }
}

static void draw(uint16_t *f) {
    clear(f, BG);
    for (int dx = -R; dx <= R; dx++) {
        int x = cx + dx;
        if (x < 0 || x >= LCD_W)
            continue;
        int h = R;
        while (h * h + dx * dx > R * R)
            h--;
        int ya = cy - h < 0 ? 0 : cy - h;
        int yb = cy + h >= LCD_H ? LCD_H - 1 : cy + h;
        uint16_t *row = f + x * NAT_W;
        for (int y = ya; y <= yb; y++)
            row[NAT_W - 1 - y] = FG;
    }
}

const scene_t ball_scene = {init, step, draw};
