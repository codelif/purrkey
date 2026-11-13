#include <stdio.h>

#include "lcd.h"
#include "pico/stdlib.h"

static uint16_t fb[2][NAT_W * NAT_H];

static inline void lput(uint16_t *f, int x, int y, uint16_t c) {
    if (x < 0 || x >= LCD_W || y < 0 || y >= LCD_H)
        return;
    f[x * NAT_W + (NAT_W - 1 - y)] = c;
}

static void lrect(uint16_t *f, int x, int y, int w, int h, uint16_t c) {
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++)
            lput(f, i, j, c);
}

static const uint8_t seg[10] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};

static void digit(uint16_t *f, int x, int y, int d, uint16_t c) {
    const int w = 12, h = 22, t = 3;
    uint8_t s = seg[d];
    if (s & 0x01) lrect(f, x, y, w, t, c);
    if (s & 0x02) lrect(f, x + w - t, y, t, h / 2, c);
    if (s & 0x04) lrect(f, x + w - t, y + h / 2, t, h / 2, c);
    if (s & 0x08) lrect(f, x, y + h - t, w, t, c);
    if (s & 0x10) lrect(f, x, y + h / 2, t, h / 2, c);
    if (s & 0x20) lrect(f, x, y, t, h / 2, c);
    if (s & 0x40) lrect(f, x, y + h / 2 - 1, w, t, c);
}

static void draw(uint16_t *f, int phase, int s) {
    for (int y = 0; y < LCD_H; y++) {
        uint16_t c = ((y + phase) / 8) & 1 ? 0xFFFF : 0x0010;
        for (int x = 0; x < LCD_W; x++)
            lput(f, x, y, c);
    }
    lrect(f, 0, 0, 58, 30, 0x0000);
    digit(f, 4, 4, s / 100 % 10, 0xFFE0);
    digit(f, 22, 4, s / 10 % 10, 0xFFE0);
    digit(f, 40, 4, s % 10, 0xFFE0);
}

int main(void) {
    stdio_init_all();
    lcd_init();
    lcd_backlight(90);

    int back = 0, phase = 0;
    while (true) {
        for (int s = 0; s < 340; s += 10) {
            int hit = 0, miss = 0;
            for (int n = 0; n < 90; n++) {
                draw(fb[back], phase, s);
                phase = (phase + 3) % 16;
                lcd_wait_line(s, 20000) ? hit++ : miss++;
                lcd_push(fb[back]);
                back ^= 1;
            }
            printf("S=%d hit=%d miss=%d\n", s, hit, miss);
        }
    }
}
