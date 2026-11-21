#pragma once

#include "proto.h"

#include <stdbool.h>

#define TUNE_LIST(X)                     \
    X(BLINK_MIN, "blink_min", 2.5f, 0.3f, 30) \
    X(BLINK_MAX, "blink_max", 6, 0.5f, 60)    \
    X(GLANCE_MIN, "glance_min", 1, 0.2f, 20)  \
    X(GLANCE_MAX, "glance_max", 3.5f, 0.3f, 30) \
    X(YAWN_MIN, "yawn_min", 40, 5, 600)       \
    X(YAWN_MAX, "yawn_max", 80, 5, 900)       \
    X(BL_MIN, "bl_min", 6, 0, 100)            \
    X(BL_MAX, "bl_max", 90, 0, 100)           \
    X(BL_GAMMA, "bl_gamma", 1, 0.2f, 4)       \
    X(BL_IDLE, "bl_idle", 90, 0, 100)         \
    X(BL_SLEEP, "bl_sleep", 5, 0, 100)        \
    X(THEME, "theme", 0, 0, THEME_COUNT - 1)  \
    X(PUPIL_DIM, "pupil_dim", 0.9f, 0, 2)     \
    X(LOUD, "loud", 100, 10, 150)             \
    X(BOB_AMP, "bob_amp", 1, 0, 3)            \
    X(TAP_AMP, "tap_amp", 1, 0, 3)            \
    X(LOW_BATT, "low_batt", 20, 0, 100)       \
    X(HOT, "hot", 85, 40, 110)                \
    X(PANT, "pant", 93, 40, 110)              \
    X(CURSOR_HOLD, "cursor_hold", 2.5f, 0, 30) \
    X(WS_HOLD, "ws_hold", 1.3f, 0, 10)        \
    X(FLINCH, "flinch", 1, 0, 3)              \
    X(SINK, "sink", 24, 0, 60)                \
    X(HOST_TIMEOUT, "host_timeout", 4, 1, 60)

enum {
#define X(id, name, def, lo, hi) T_##id,
    TUNE_LIST(X)
#undef X
        T_COUNT
};

extern float tune[T_COUNT];
#define T(id) tune[T_##id]

void tune_load(void);
bool tune_save(void);
void tune_reset(void);
bool tune_set(int id, float v);
const char *tune_name(int id);
float tune_min(int id);
float tune_max(int id);
