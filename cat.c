#include "bootsel.h"
#include "cat.h"
#include "ccid.h"
#include "ctap.h"
#include "hid.h"
#include "lcd.h"
#include "link.h"
#include "mgmt.h"
#include "pgp.h"
#include "pico/multicore.h"
#include "pico/rand.h"
#include "pico/stdlib.h"
#include "prompt.h"
#include "totp.h"
#include "tune.h"

#define SYNC_LINE 280

static uint16_t fb[2][NAT_W * NAT_H];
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
        if (totp_ui_active())
            totp_ui_draw(fb[back]);
        else
            draw_cat(fb[back], anim_pose());
        lcd_sync(SYNC_LINE);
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
