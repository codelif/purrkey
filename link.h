#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "proto.h"

extern cat_state_t link_state;

void link_poll(void);
bool link_host(void);
void link_send(uint8_t type, const void *p, size_t n);
void link_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
