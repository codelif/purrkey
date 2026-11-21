#pragma once

#include <stdbool.h>
#include <stdint.h>

enum {
    K_BG, K_MOUTH, K_PUPIL, K_TRACK, K_ARC, K_LASH, K_LINE, K_WHISK, K_TOE, K_RIM, K_FUR, K_EAR, K_PAW, K_SHINE,
    K_INNER, K_NOSE, K_EYE, K_NOTE, K_ZZZ, K_METER, K_OVER, K_MIC, K_CAM, K_YELLOW, K_SWEAT, K_DOT, K_LEAF, K_FLAME,
    K_COUNT
};

extern uint16_t pal[K_COUNT];

bool theme_step(float dt);
