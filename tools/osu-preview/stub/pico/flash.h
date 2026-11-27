#pragma once
#define PICO_OK 0
static inline int flash_safe_execute(void (*f)(void *), void *a, unsigned t) { return 0; }
