#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void osu_packet(uint8_t type, const uint8_t *d, size_t n);
void osu_draw(uint16_t *f);
bool osu_active(void);
bool osu_gaze(float *gx, float *gy);
// true once per beat of the current timing point while osu is up and the song runs
bool osu_beat(float *period);
