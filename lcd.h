#pragma once

#include <stdint.h>

#define LCD_W 240
#define LCD_H 135

void lcd_init(void);
void lcd_backlight(uint8_t percent);
void lcd_push(const uint16_t *fb);
void lcd_wait(void);
