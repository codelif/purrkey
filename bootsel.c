#include "bootsel.h"

#include "hardware/gpio.h"
#include "hardware/structs/ioqspi.h"
#include "hardware/structs/sio.h"
#include "hardware/sync.h"
#include "pico/platform.h"

static spin_lock_t *lock;
static bool last;

void bootsel_init(void) { lock = spin_lock_init(spin_lock_claim_unused(true)); }

void bootsel_block(void) { spin_lock_unsafe_blocking(lock); }

void bootsel_unblock(void) { spin_unlock_unsafe(lock); }

bool __no_inline_not_in_flash_func(bootsel_down)(void) {
    if (!spin_try_lock_unsafe(lock))
        return last;
    uint32_t irq = save_and_disable_interrupts();
    hw_write_masked(&ioqspi_hw->io[1].ctrl, GPIO_OVERRIDE_LOW << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB,
                    IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);
    for (volatile int i = 0; i < 1000; i++)
        ;
    bool down = !(sio_hw->gpio_hi_in & SIO_GPIO_HI_IN_QSPI_CSN_BITS);
    hw_write_masked(&ioqspi_hw->io[1].ctrl, GPIO_OVERRIDE_NORMAL << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB,
                    IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);
    restore_interrupts(irq);
    spin_unlock_unsafe(lock);
    return last = down;
}
