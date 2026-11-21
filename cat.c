#include "bootsel.h"
#include "cat.h"
#include "lcd.h"
#include "link.h"
#include "pico/rand.h"
#include "pico/stdlib.h"
#include "tune.h"

#define SYNC_LINE 280

static uint16_t fb[2][NAT_W * NAT_H];

int main(void) {
    stdio_init_all();
    tune_load();
    lcd_init();
    anim_init(get_rand_32());
    lcd_backlight(anim_backlight());

    int back = 0;
    bool held = false;
    while (true) {
        draw_cat(fb[back], anim_pose());
        lcd_sync(SYNC_LINE);
        lcd_push(fb[back]);
        lcd_backlight(anim_backlight() + 0.5f);
        back ^= 1;

        bool down = bootsel_down();
        if (down && !held)
            anim_pet();
        held = down;

        link_poll();
        lcd_flip((link_state.have & H_FLIP) && link_state.flip);
        anim_step();
    }
}
