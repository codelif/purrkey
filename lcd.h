#pragma once

#include <stdbool.h>
#include <stdint.h>

#define LCD_W 240
#define LCD_H 135
#define NAT_W 135
#define NAT_H 240

void lcd_init(void);
void lcd_backlight(uint8_t percent);
void lcd_push(const uint16_t *fb);
void lcd_flip(bool on);
void lcd_wait(void);
uint64_t lcd_read_raw(uint8_t c, int nbits);
int lcd_scanline(void);
bool lcd_wait_line(int line, uint32_t timeout_us);
bool lcd_sync(int line);
