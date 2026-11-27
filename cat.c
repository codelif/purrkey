#include "bootsel.h"
#include "cat.h"
#include "ccid.h"
#include "ctap.h"
#include "hid.h"
#include "lcd.h"
#include "link.h"
#include "mgmt.h"
#include "osu.h"
#include "pgp.h"
#include "pico/multicore.h"
#include "pico/rand.h"
#include "pico/stdlib.h"
#include "prompt.h"
#include "totp.h"
#include "tune.h"

#define SYNC_LINE 280

static union {
    uint16_t fb[2][NAT_W * NAT_H];
    uint8_t lend[FB_LEND_SIZE];
} ram __attribute__((aligned(8)));
static uint16_t (*const fb)[NAT_W * NAT_H] = ram.fb;
static volatile bool want, lent;

void *fb_borrow(void) {
    if (get_core_num() == 0) {
        lcd_wait();
        lent = true;
    } else {
        want = true;
        while (!lent)
            busy_wait_us(100);
    }
    __dmb();
    return ram.lend;
}

void fb_return(void) {
    __dmb();
    if (get_core_num() == 0) {
        lent = false;
        return;
    }
    want = false;
    while (lent)
        busy_wait_us(100);
}

static uint32_t core1_stack[4096];

int main(void) {
    bootsel_init();
    hid_init();
    ccid_init();
    stdio_init_all();
    tune_load();
    multicore_launch_core1_with_stack(ctap_core1, core1_stack, sizeof core1_stack);
    lcd_init();
    anim_init(get_rand_32());
    lcd_backlight(anim_backlight());

    int back = 0;
    while (true) {
        if (want != lent) {
            if (want)
                lcd_wait();
            __dmb();
            lent = want;
        }
        if (!lent && totp_ui_active())
            totp_ui_draw(fb[back]);
        else if (!lent) {
            draw_cat(fb[back], anim_pose());
            osu_draw(fb[back]);
        }
        lcd_sync(SYNC_LINE);
        if (!lent)
            lcd_push(fb[back]);
        lcd_backlight(anim_backlight() + 0.5f);
        back ^= 1;

        input_step(bootsel_down());
        link_poll();
        ctap_ui();
        mgmt_ui();
        pgp_ui();
        totp_ui_poll();
        lcd_flip((link_state.have & H_FLIP) && link_state.flip);
        anim_step();
    }
}
