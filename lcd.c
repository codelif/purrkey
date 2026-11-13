#include "lcd.h"

#include "hardware/dma.h"
#include "hardware/pwm.h"
#include "hardware/spi.h"
#include "pico/stdlib.h"

#define LCD_SPI spi1
#define LCD_BAUD (75 * 1000 * 1000)

#define PIN_DC 8
#define PIN_CS 9
#define PIN_SCK 10
#define PIN_MOSI 11
#define PIN_RST 12
#define PIN_BL 25

#define X_OFF 52
#define Y_OFF 40

static const uint8_t init_seq[] = {
    0x36, 1, 0x00,
    0x3A, 1, 0x05,
    0xB2, 5, 0x0C, 0x0C, 0x00, 0x33, 0x33,
    0xB7, 1, 0x35,
    0xBB, 1, 0x19,
    0xC0, 1, 0x2C,
    0xC2, 1, 0x01,
    0xC3, 1, 0x12,
    0xC4, 1, 0x20,
    0xC6, 1, 0x0F,
    0xD0, 2, 0xA4, 0xA1,
    0xE0, 14, 0xD0, 0x04, 0x0D, 0x11, 0x13, 0x2B, 0x3F, 0x54, 0x4C, 0x18, 0x0D, 0x0B, 0x1F, 0x23,
    0xE1, 14, 0xD0, 0x04, 0x0C, 0x11, 0x13, 0x2C, 0x3F, 0x44, 0x51, 0x2F, 0x1F, 0x1F, 0x20, 0x23,
    0x21, 0,
};

static int dma_ch;
static bool dma_busy;

static void cmd(uint8_t c, const uint8_t *data, size_t len) {
    gpio_put(PIN_CS, 0);
    gpio_put(PIN_DC, 0);
    spi_write_blocking(LCD_SPI, &c, 1);
    if (len) {
        gpio_put(PIN_DC, 1);
        spi_write_blocking(LCD_SPI, data, len);
    }
    gpio_put(PIN_CS, 1);
}

static void out_pin(uint pin, bool level) {
    gpio_init(pin);
    gpio_set_dir(pin, GPIO_OUT);
    gpio_put(pin, level);
}

void lcd_backlight(uint8_t percent) {
    pwm_set_gpio_level(PIN_BL, percent > 100 ? 100 : percent);
}

void lcd_init(void) {
    spi_init(LCD_SPI, LCD_BAUD);
    gpio_set_function(PIN_SCK, GPIO_FUNC_SPI);
    gpio_set_function(PIN_MOSI, GPIO_FUNC_SPI);

    out_pin(PIN_CS, 1);
    out_pin(PIN_DC, 1);
    out_pin(PIN_RST, 1);

    gpio_set_function(PIN_BL, GPIO_FUNC_PWM);
    uint slice = pwm_gpio_to_slice_num(PIN_BL);
    pwm_set_wrap(slice, 99);
    pwm_set_clkdiv(slice, 50.f);
    pwm_set_gpio_level(PIN_BL, 0);
    pwm_set_enabled(slice, true);

    sleep_ms(10);
    gpio_put(PIN_RST, 0);
    sleep_ms(10);
    gpio_put(PIN_RST, 1);
    sleep_ms(120);

    for (size_t i = 0; i < sizeof init_seq;) {
        uint8_t c = init_seq[i], n = init_seq[i + 1];
        cmd(c, &init_seq[i + 2], n);
        i += 2 + n;
    }
    cmd(0x11, NULL, 0);
    sleep_ms(120);
    cmd(0x29, NULL, 0);

    dma_ch = dma_claim_unused_channel(true);
    dma_channel_config cfg = dma_channel_get_default_config(dma_ch);
    channel_config_set_transfer_data_size(&cfg, DMA_SIZE_16);
    channel_config_set_dreq(&cfg, spi_get_dreq(LCD_SPI, true));
    dma_channel_configure(dma_ch, &cfg, &spi_get_hw(LCD_SPI)->dr, NULL, 0, false);
}

void lcd_wait(void) {
    if (!dma_busy)
        return;
    dma_channel_wait_for_finish_blocking(dma_ch);
    while (spi_is_busy(LCD_SPI))
        tight_loop_contents();
    gpio_put(PIN_CS, 1);
    spi_set_format(LCD_SPI, 8, SPI_CPOL_0, SPI_CPHA_0, SPI_MSB_FIRST);
    dma_busy = false;
}

static inline void bb_half(void) {
    busy_wait_us_32(1);
}

uint64_t lcd_read_raw(uint8_t c, int nbits) {
    lcd_wait();

    gpio_init(PIN_SCK);
    gpio_set_dir(PIN_SCK, GPIO_OUT);
    gpio_put(PIN_SCK, 0);
    gpio_init(PIN_MOSI);
    gpio_set_dir(PIN_MOSI, GPIO_OUT);
    gpio_disable_pulls(PIN_MOSI);

    gpio_put(PIN_CS, 0);
    gpio_put(PIN_DC, 0);
    for (int i = 7; i >= 0; i--) {
        gpio_put(PIN_MOSI, (c >> i) & 1);
        bb_half();
        gpio_put(PIN_SCK, 1);
        bb_half();
        gpio_put(PIN_SCK, 0);
    }
    gpio_put(PIN_DC, 1);
    gpio_set_dir(PIN_MOSI, GPIO_IN);

    uint64_t v = 0;
    for (int i = 0; i < nbits; i++) {
        bb_half();
        gpio_put(PIN_SCK, 1);
        v = (v << 1) | gpio_get(PIN_MOSI);
        bb_half();
        gpio_put(PIN_SCK, 0);
    }

    gpio_put(PIN_CS, 1);
    gpio_set_dir(PIN_MOSI, GPIO_OUT);
    gpio_set_function(PIN_SCK, GPIO_FUNC_SPI);
    gpio_set_function(PIN_MOSI, GPIO_FUNC_SPI);
    return v;
}

int lcd_scanline(void) {
    int a = (lcd_read_raw(0x45, 24) >> 7) & 0x3FF;
    int b = (lcd_read_raw(0x45, 24) >> 7) & 0x3FF;
    return (b >= a && b - a <= 4) ? b : -1;
}

bool lcd_wait_line(int line, uint32_t timeout_us) {
    uint64_t t0 = time_us_64();
    while (time_us_64() - t0 < timeout_us) {
        int v = lcd_scanline();
        if (v >= line && v < line + 10)
            return true;
    }
    return false;
}

#define SYNC_MARGIN_US 500
#define SYNC_SLACK_US 1000
#define SYNC_FULL_US 20000

static uint64_t last_hit;
static uint32_t period_us;

static bool poll_until(int line, uint64_t deadline) {
    while (time_us_64() < deadline) {
        int v = lcd_scanline();
        if (v >= line && v < line + 10)
            return true;
    }
    return false;
}

bool lcd_sync(int line) {
    uint64_t now = time_us_64();
    uint64_t deadline;
    if (last_hit && period_us) {
        uint64_t pred = last_hit + period_us;
        while (pred + SYNC_SLACK_US < now)
            pred += period_us;
        if (pred - SYNC_MARGIN_US > now)
            sleep_until(from_us_since_boot(pred - SYNC_MARGIN_US));
        deadline = pred + SYNC_SLACK_US;
    } else {
        deadline = now + SYNC_FULL_US;
    }

    if (!poll_until(line, deadline)) {
        last_hit = 0;
        return false;
    }

    uint64_t hit = time_us_64();
    if (last_hit) {
        uint32_t d = hit - last_hit;
        if (period_us) {
            uint32_t n = (d + period_us / 2) / period_us;
            uint32_t s = n ? d / n : 0;
            if (s > period_us - period_us / 20 && s < period_us + period_us / 20)
                period_us = (7 * period_us + s) / 8;
        } else if (d > 10000 && d < 25000) {
            period_us = d;
        }
    }
    last_hit = hit;
    return true;
}

void lcd_push(const uint16_t *fb) {
    lcd_wait();

    uint16_t x0 = X_OFF, x1 = X_OFF + NAT_W - 1;
    uint16_t y0 = Y_OFF, y1 = Y_OFF + NAT_H - 1;
    uint8_t ca[] = {x0 >> 8, x0 & 0xFF, x1 >> 8, x1 & 0xFF};
    uint8_t ra[] = {y0 >> 8, y0 & 0xFF, y1 >> 8, y1 & 0xFF};
    cmd(0x2A, ca, sizeof ca);
    cmd(0x2B, ra, sizeof ra);

    uint8_t ramwr = 0x2C;
    gpio_put(PIN_CS, 0);
    gpio_put(PIN_DC, 0);
    spi_write_blocking(LCD_SPI, &ramwr, 1);
    gpio_put(PIN_DC, 1);

    spi_set_format(LCD_SPI, 16, SPI_CPOL_0, SPI_CPHA_0, SPI_MSB_FIRST);
    dma_channel_transfer_from_buffer_now(dma_ch, fb, NAT_W * NAT_H);
    dma_busy = true;
}
