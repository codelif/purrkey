#pragma once

#include <stdint.h>

typedef struct {
    void (*init)(void);
    void (*step)(void);
    void (*draw)(uint16_t *f);
} scene_t;

extern const scene_t ball_scene, bricks_scene, pong_scene;
