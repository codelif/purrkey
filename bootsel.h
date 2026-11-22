#pragma once

#include <stdbool.h>

void bootsel_init(void);
void bootsel_block(void);
void bootsel_unblock(void);
bool bootsel_down(void);
