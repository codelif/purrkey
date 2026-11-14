#include "bootsel.h"
#include "lcd.h"
#include "pico/stdlib.h"
#include "scene.h"

#define SYNC_LINE 280

static uint16_t fb[2][NAT_W * NAT_H];
static const scene_t *const scenes[] = {&ball_scene, &bricks_scene, &pong_scene};
#define NSCENES (int)(sizeof scenes / sizeof scenes[0])

int main(void) {
    stdio_init_all();
    lcd_init();
    lcd_backlight(90);

    int cur = 0, back = 0;
    bool held = false;
    scenes[cur]->init();

    while (true) {
        scenes[cur]->draw(fb[back]);
        lcd_sync(SYNC_LINE);
        lcd_push(fb[back]);
        back ^= 1;

        bool down = bootsel_down();
        if (down && !held) {
            cur = (cur + 1) % NSCENES;
            scenes[cur]->init();
        } else {
            scenes[cur]->step();
        }
        held = down;
    }
}
