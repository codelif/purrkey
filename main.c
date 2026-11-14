#include "hardware/gpio.h"
#include "hardware/structs/ioqspi.h"
#include "hardware/structs/sio.h"
#include "hardware/sync.h"
#include "lcd.h"
#include "pico/stdlib.h"
#include "scene.h"

#define SYNC_LINE 280

static uint16_t fb[2][NAT_W * NAT_H];
static const scene_t *const scenes[] = {&ball_scene, &bricks_scene, &pong_scene};
#define NSCENES (int)(sizeof scenes / sizeof scenes[0])

static bool __no_inline_not_in_flash_func(bootsel_down)(void) {
    uint32_t irq = save_and_disable_interrupts();
    hw_write_masked(&ioqspi_hw->io[1].ctrl, GPIO_OVERRIDE_LOW << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB,
                    IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);
    for (volatile int i = 0; i < 1000; i++)
        ;
    bool down = !(sio_hw->gpio_hi_in & SIO_GPIO_HI_IN_QSPI_CSN_BITS);
    hw_write_masked(&ioqspi_hw->io[1].ctrl, GPIO_OVERRIDE_NORMAL << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB,
                    IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);
    restore_interrupts(irq);
    return down;
}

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
