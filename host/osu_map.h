#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { HO_CIRCLE = 1, HO_SLIDER, HO_SPINNER };

typedef struct {
    float x, y;
} v2;

typedef struct {
    int kind, t, end, spans, combo, combo_off, stack, npts, col;
    float x, y, ex, ey;
    v2 *pts;
} hobj_t;

typedef struct {
    double t, beat;
    bool kiai;
} beat_t;

typedef struct {
    float cs, ar, od, radius, preempt, fadein;
    int version, ncol;
    uint8_t col[8][3], pal[8][3];
    int pal_n;
    hobj_t *o;
    int n;
    beat_t *beats;
    int nbeats;
    int (*brk)[2];
    int nbrk;
} omap_t;

// osu px (512x384), positions already stacked and flipped for hr
int omap_load(omap_t *m, const char *path, bool hr, bool ez);
void omap_free(omap_t *m);
// mirrors lazer: beatmap colours if enabled, else the skin's, then the normalisation pass. 0 = skin unknown, legacy defaults used
int omap_colours(omap_t *m, const char *game_ini);
