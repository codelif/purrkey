#pragma once
#include <stdint.h>
#include <stdbool.h>
extern uint64_t sim_us;
static inline uint64_t time_us_64(void) { return sim_us; }
typedef uint64_t absolute_time_t;
static inline absolute_time_t get_absolute_time(void) { return sim_us; }
static inline uint32_t to_ms_since_boot(absolute_time_t t) { return t / 1000; }
