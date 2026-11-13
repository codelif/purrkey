#include "lcd.h"
#include "pico/stdlib.h"

#define BG 0x0010
#define FG 0xFFFF
#define R 24
#define SYNC_LINE 280

static uint16_t fb[2][NAT_W * NAT_H];

static void draw(uint16_t *f, int cx, int cy) {
    for (int i = 0; i < NAT_W * NAT_H; i++)
        f[i] = BG;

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

int main(void) {
    stdio_init_all();
    lcd_init();
    lcd_backlight(90);

    int cx = LCD_W / 2, cy = LCD_H / 2;
    int vx = 3, vy = 2;
    int back = 0;

    while (true) {
        draw(fb[back], cx, cy);
        lcd_wait_line(SYNC_LINE, 20000);
        lcd_push(fb[back]);
        back ^= 1;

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
}
