#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void mgmt_submit(const uint8_t *p, size_t n);
void mgmt_ui(void);
void mgmt_tick(void);
bool mgmt_restoring(void);
