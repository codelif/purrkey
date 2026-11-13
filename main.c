#include "lcd.h"
#include "pico/stdlib.h"

#define BG 0x0010
#define FG 0xFFFF
#define R 24
#define FRAME_US 16667

static uint16_t fb[2][LCD_W * LCD_H];

static void draw(uint16_t *f, int cx, int cy) {
    for (int i = 0; i < LCD_W * LCD_H; i++)
        f[i] = BG;

    for (int dy = -R; dy <= R; dy++) {
        int y = cy + dy;
        if (y < 0 || y >= LCD_H)
            continue;
        int w = R;
        while (w * w + dy * dy > R * R)
            w--;
        int xa = cx - w < 0 ? 0 : cx - w;
        int xb = cx + w >= LCD_W ? LCD_W - 1 : cx + w;
        uint16_t *row = f + y * LCD_W;
        for (int x = xa; x <= xb; x++)
            row[x] = FG;
    }
}

int main(void) {
    stdio_init_all();
    lcd_init();
    lcd_backlight(90);

    int cx = LCD_W / 2, cy = LCD_H / 2;
    int vx = 3, vy = 2;
    int back = 0;
    absolute_time_t next = get_absolute_time();

    while (true) {
        draw(fb[back], cx, cy);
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

        next = delayed_by_us(next, FRAME_US);
        sleep_until(next);
    }
}
