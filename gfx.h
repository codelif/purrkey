#pragma once

#include <stdint.h>

#include "lcd.h"

static inline void put(uint16_t *f, int x, int y, uint16_t c) {
    if ((unsigned)x < LCD_W && (unsigned)y < LCD_H)
        f[x * NAT_W + NAT_W - 1 - y] = c;
}

static inline void fill_rect(uint16_t *f, int x0, int y0, int w, int h, uint16_t c) {
    int x1 = x0 + w, y1 = y0 + h;
    if (x0 < 0)
        x0 = 0;
    if (y0 < 0)
        y0 = 0;
    if (x1 > LCD_W)
        x1 = LCD_W;
    if (y1 > LCD_H)
        y1 = LCD_H;
    for (int x = x0; x < x1; x++) {
        uint16_t *row = f + x * NAT_W + NAT_W - 1;
        for (int y = y0; y < y1; y++)
            row[-y] = c;
    }
}

static inline void clear(uint16_t *f, uint16_t c) {
    for (int i = 0; i < NAT_W * NAT_H; i++)
        f[i] = c;
}

static inline uint32_t xs(uint32_t *s) {
    *s ^= *s << 13;
    *s ^= *s >> 17;
    *s ^= *s << 5;
    return *s;
}
