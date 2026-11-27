#include "lcd.h"

#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/pio.h"
#include "hardware/pwm.h"
#include "hardware/sync.h"
#include "lcd.pio.h"
#include "pico/stdlib.h"

#define PIN_DC 8
#define PIN_CS 9
#define PIN_SCK 10
#define PIN_MOSI 11
#define PIN_RST 12
#define PIN_BL 25

#define X_OFF 52
#define Y_OFF 40

#define SM_TX8 0
#define SM_TX16 1
#define SM_SCAN 2
#define SM_CTL 3
#define SPI_HZ 75000000u
#define SCAN_HZ 6250000u

static const PIO pio = pio0;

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
static bool dma_busy, flipped;
static uint scan_off;
static volatile bool scan_hit;
static volatile uint64_t scan_hit_us;

static void ctl(bool cs, bool dc) {
    pio_sm_set_pins_with_mask(pio, SM_CTL, (cs << PIN_CS) | (dc << PIN_DC), (1u << PIN_CS) | (1u << PIN_DC));
}

static void bus_idle(void) {
    pio_sm_set_pins_with_mask(pio, SM_CTL, (1u << PIN_CS) | (1u << PIN_DC),
                              (1u << PIN_CS) | (1u << PIN_DC) | (1u << PIN_SCK) | (1u << PIN_MOSI));
    pio_sm_set_consecutive_pindirs(pio, SM_CTL, PIN_DC, 4, true);
}

static void tx_idle(uint sm) {
    uint32_t m = 1u << (sm + PIO_FDEBUG_TXSTALL_LSB);
    pio->fdebug = m;
    while (!(pio->fdebug & m))
        tight_loop_contents();
}

static void send8(const uint8_t *b, size_t n) {
    pio_sm_set_enabled(pio, SM_TX8, true);
    for (size_t i = 0; i < n; i++)
        pio_sm_put_blocking(pio, SM_TX8, (uint32_t)b[i] << 24);
    tx_idle(SM_TX8);
    pio_sm_set_enabled(pio, SM_TX8, false);
}

static void cmd(uint8_t c, const uint8_t *data, size_t len) {
    ctl(0, 0);
    send8(&c, 1);
    if (len) {
        ctl(0, 1);
        send8(data, len);
    }
    ctl(1, 1);
}

static void tx_sm_init(uint sm, uint off, bool three, float div, uint bits) {
    pio_sm_config c = three ? lcd_tx3_program_get_default_config(off) : lcd_tx_program_get_default_config(off);
    sm_config_set_out_pins(&c, PIN_MOSI, 1);
    sm_config_set_sideset_pins(&c, PIN_SCK);
    sm_config_set_out_shift(&c, false, true, bits);
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_TX);
    sm_config_set_clkdiv(&c, div);
    pio_sm_init(pio, sm, off, &c);
}

static void scan_irq(void) {
    pio_interrupt_clear(pio, 0);
    scan_hit_us = time_us_64();
    scan_hit = true;
    __sev();
}

static void scan_sm_init(void) {
    scan_off = pio_add_program(pio, &lcd_scan_program);
    pio_sm_config c = lcd_scan_program_get_default_config(scan_off);
    sm_config_set_set_pins(&c, PIN_DC, 4);
    sm_config_set_out_pins(&c, PIN_MOSI, 1);
    sm_config_set_in_pins(&c, PIN_MOSI);
    sm_config_set_sideset_pins(&c, PIN_SCK);
    sm_config_set_out_shift(&c, false, false, 32);
    sm_config_set_in_shift(&c, false, false, 32);
    sm_config_set_clkdiv_int_frac(&c, clock_get_hz(clk_sys) / SCAN_HZ, 0);
    pio_sm_init(pio, SM_SCAN, scan_off, &c);

    pio_set_irq0_source_enabled(pio, pis_interrupt0, true);
    irq_set_exclusive_handler(PIO0_IRQ_0, scan_irq);
    irq_set_enabled(PIO0_IRQ_0, true);
}

static void scan_start(int line) {
    scan_hit = false;
    pio_sm_restart(pio, SM_SCAN);
    pio_sm_clear_fifos(pio, SM_SCAN);
    pio_sm_exec(pio, SM_SCAN, pio_encode_jmp(scan_off + lcd_scan_offset_start));
    pio_sm_put(pio, SM_SCAN, line);
    pio_sm_set_enabled(pio, SM_SCAN, true);
}

static void scan_stop(void) {
    pio_sm_set_enabled(pio, SM_SCAN, false);
    pio_interrupt_clear(pio, 0);
    bus_idle();
}

static void out_pin(uint pin, bool level) {
    gpio_init(pin);
    gpio_set_dir(pin, GPIO_OUT);
    gpio_put(pin, level);
}

static void pins_to_pio(void) {
    for (uint p = PIN_DC; p <= PIN_MOSI; p++)
        pio_gpio_init(pio, p);
}

void lcd_backlight(uint8_t percent) {
    pwm_set_gpio_level(PIN_BL, percent > 100 ? 100 : percent);
}

void lcd_init(void) {
    for (uint sm = 0; sm < 4; sm++)
        pio_sm_claim(pio, sm);

    uint32_t sys = clock_get_hz(clk_sys);
    uint n = (sys + SPI_HZ / 2) / SPI_HZ;
    bool three = n == 3;
    uint tx_off = pio_add_program(pio, three ? &lcd_tx3_program : &lcd_tx_program);
    float div = three ? 1.f : n / 2.f;
    tx_sm_init(SM_TX8, tx_off, three, div, 8);
    tx_sm_init(SM_TX16, tx_off, three, div, 16);
    scan_sm_init();
    bus_idle();
    pins_to_pio();

    out_pin(PIN_RST, 1);

    gpio_set_function(PIN_BL, GPIO_FUNC_PWM);
    uint slice = pwm_gpio_to_slice_num(PIN_BL);
    pwm_set_wrap(slice, 99);
    pwm_set_clkdiv(slice, sys / 3e6f);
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
    channel_config_set_dreq(&cfg, pio_get_dreq(pio, SM_TX16, true));
    dma_channel_configure(dma_ch, &cfg, &pio->txf[SM_TX16], NULL, 0, false);
}

void lcd_wait(void) {
    if (!dma_busy)
        return;
    dma_channel_wait_for_finish_blocking(dma_ch);
    tx_idle(SM_TX16);
    pio_sm_set_enabled(pio, SM_TX16, false);
    ctl(1, 1);
    dma_busy = false;
}

static inline void bb_half(void) {
    busy_wait_us_32(1);
}

uint64_t lcd_read_raw(uint8_t c, int nbits) {
    lcd_wait();

    out_pin(PIN_CS, 1);
    out_pin(PIN_DC, 1);
    out_pin(PIN_SCK, 0);
    out_pin(PIN_MOSI, 0);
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
    bus_idle();
    pins_to_pio();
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
static uint32_t gap_cand;

bool lcd_sync(int line) {
    lcd_wait();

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

    // rdscl answers one read late, so burn one full read before arming or the stale line can match instantly
    scan_start(0xFFFF);
    uint64_t fl = time_us_64();
    while (pio_sm_is_rx_fifo_empty(pio, SM_SCAN) && time_us_64() - fl < 50)
        tight_loop_contents();
    scan_stop();

    scan_start(line);
    while (!scan_hit)
        if (best_effort_wfe_or_timeout(from_us_since_boot(deadline)))
            break;
    scan_stop();

    if (!scan_hit) {
        last_hit = 0;
        period_us = 0;
        gap_cand = 0;
        return false;
    }

    uint64_t hit = scan_hit_us;
    if (last_hit) {
        uint32_t d = hit - last_hit;
        if (period_us) {
            uint32_t n = (d + period_us / 2) / period_us;
            uint32_t s = n ? d / n : 0;
            if (s > period_us - period_us / 20 && s < period_us + period_us / 20)
                period_us = (7 * period_us + s) / 8;
        } else if (d > 10000 && d < 25000) {
            if (gap_cand && d > gap_cand - gap_cand / 20 && d < gap_cand + gap_cand / 20)
                period_us = (d + gap_cand) / 2;
            else
                gap_cand = d;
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
    ctl(0, 0);
    send8(&ramwr, 1);
    ctl(0, 1);

    // reading the frame backwards is a 180 turn, the panel still fills top down so scanline sync holds
    dma_channel_config cfg = dma_get_channel_config(dma_ch);
    if (flipped)
        cfg.ctrl |= DMA_CH0_CTRL_TRIG_INCR_READ_REV_BITS;
    else
        cfg.ctrl &= ~DMA_CH0_CTRL_TRIG_INCR_READ_REV_BITS;
    dma_channel_set_config(dma_ch, &cfg, false);

    pio_sm_set_enabled(pio, SM_TX16, true);
    dma_channel_transfer_from_buffer_now(dma_ch, flipped ? fb + NAT_W * NAT_H - 1 : fb, NAT_W * NAT_H);
    dma_busy = true;
}

void lcd_flip(bool on) { flipped = on; }
