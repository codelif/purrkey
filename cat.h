#pragma once

#include <stdbool.h>
#include <stdint.h>

#define DT (1.f / 58.8f)
#define HEAD_Y 106.f
#define NPART 8
#define SIGN_X0 24
#define SIGN_X1 216
#define SIGN_Y 88
#define SIGN_H 45

typedef struct {
    float x, y, age, life, size;
} part_t;

typedef struct {
    float hx, hy, sx, sy, tilt, face;
    float gaze_x, gaze_y, pupil_w;
    float lid, happy, yawn, pant;
    float ear[2], ear_flat;
    float paw_x[2], paw_y[2], arm[2];
    float whisker, blush;
    float meter, meter_v, dot, mic, cam, bolt, unplug, unplug_k, leaf, flame, glyph_k, question, sweat;
    float bar, bar_left, bar_tint, bar_shim, shim_x, icon, icon_dy, icon_grey, check;
    float sign, sign_y, sign_left;
    int sign_idx;
    int64_t sign_ms;
    uint8_t icon_kind, res;
    part_t notes[NPART], z[NPART];
} pose_t;

// the pin kdf borrows both framebuffers, the panel keeps showing its last frame meanwhile
#define FB_LEND_SIZE (128 * 1024)
void *fb_borrow(void);
void fb_return(void);

void anim_init(uint32_t seed);
void anim_step(void);
void anim_pet(void);
void anim_double(void);
void anim_prompt(uint8_t kind);
void anim_prompt_done(uint8_t result);
const pose_t *anim_pose(void);
float anim_backlight(void);

void draw_cat(uint16_t *f, const pose_t *p);
