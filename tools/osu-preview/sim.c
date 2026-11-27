#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <zlib.h>
#include "cat.h"
#include "crypto.h"
#include "lcd.h"
#include "link.h"
#include "osu.h"
#include "prompt.h"
#include "proto.h"
#include "theme.h"
#include "totp.h"
#include "tune.h"
#include "host/osu_map.h"

uint64_t sim_us;
cat_state_t link_state;
static prompt_view_t pv;
const prompt_view_t *prompt_view(void) { return &pv; }
void cr_wipe(void *p, size_t n) { memset(p, 0, n); }
bool totp_get(int i, totp_rec_t *o) { return false; }
bool totp_time(int64_t *ms) { return false; }
uint32_t totp_code(const totp_rec_t *r, int64_t ms, int *l) { return 0; }
int totp_ui_banner_idx(void) { return -1; }
void link_send(uint8_t t, const void *p, size_t n) {}
void link_log(const char *f, ...) {}
bool link_host(void) { return true; }

static uint16_t fb[NAT_W * NAT_H];

static void chunk(FILE *o, const char *t, const uint8_t *d, uint32_t n) {
    uint8_t h[8] = {n >> 24, n >> 16, n >> 8, n, t[0], t[1], t[2], t[3]};
    fwrite(h, 1, 8, o);
    fwrite(d, 1, n, o);
    uint32_t c = crc32(crc32(0, (const uint8_t *)t, 4), d, n);
    uint8_t cc[4] = {c >> 24, c >> 16, c >> 8, c};
    fwrite(cc, 1, 4, o);
}

static void png(const char *path, const uint16_t *f) {
    static uint8_t raw[LCD_H * (1 + LCD_W * 3)];
    for (int y = 0; y < LCD_H; y++) {
        uint8_t *r = raw + y * (1 + LCD_W * 3);
        r[0] = 0;
        for (int x = 0; x < LCD_W; x++) {
            uint16_t c = f[x * NAT_W + NAT_W - 1 - y];
            r[1 + x * 3] = (c >> 11) * 255 / 31, r[2 + x * 3] = ((c >> 5) & 63) * 255 / 63, r[3 + x * 3] = (c & 31) * 255 / 31;
        }
    }
    uLongf zn = compressBound(sizeof raw);
    uint8_t *z = malloc(zn);
    compress2(z, &zn, raw, sizeof raw, 6);
    FILE *o = fopen(path, "wb");
    if (!o) {
        perror(path);
        exit(1);
    }
    static const uint8_t sig[] = {137, 80, 78, 71, 13, 10, 26, 10};
    fwrite(sig, 1, 8, o);
    uint8_t ihdr[13] = {0, 0, LCD_W >> 8, LCD_W & 255, 0, 0, 0, LCD_H, 8, 2, 0, 0, 0};
    chunk(o, "IHDR", ihdr, 13);
    chunk(o, "IDAT", z, zn);
    chunk(o, "IEND", (const uint8_t *)"", 0);
    fclose(o);
    free(z);
}

static void pkt(uint8_t t, const void *p, size_t n) { osu_packet(t, p, n); }
static int16_t q(float v) { return (int16_t)lroundf(v * OSU_FX); }

// renders the firmware's cat + osu overlay for a real map with a fake autoplay, one png every `every` frames
int main(int c, char **v) {
    if (c < 7) {
        fprintf(stderr, "usage: %s map.osu theme start_ms frames every outdir [game.ini]\n", v[0]);
        return 1;
    }
    tune_reset();
    tune[T_THEME] = atoi(v[2]);
    for (int i = 0; i < 200; i++)
        theme_step(0.1f);
    anim_init(1234);
    omap_t m;
    if (omap_load(&m, v[1], 0, 0)) {
        fprintf(stderr, "%s: can't load map\n", v[1]);
        return 2;
    }
    omap_colours(&m, c > 7 ? v[7] : "/dev/null");
    double start = atof(v[3]);
    int frames = atoi(v[4]), every = atoi(v[5]);
    cat_osu_map_t mp = {1, OS_PLAY, m.pal_n};
    memcpy(mp.pal, m.pal, sizeof mp.pal);
    float od = m.od;
    mp.radius = m.radius * 16, mp.preempt = m.preempt, mp.fadein = m.fadein;
    mp.w300 = 80 - 6 * od, mp.w100 = 140 - 8 * od, mp.w50 = 200 - 10 * od;
    pkt(P_OSU_MAP, &mp, sizeof mp);
    int sent = 0, judged = 0;
    double prof = 0, profmax = 0;
    for (int fr = 0; fr < frames; fr++) {
        double t = start + fr * 1000.0 / 58.8;
        sim_us = (uint64_t)(fr * 1e6 / 58.8) + 1000000;
        if (fr % 6 == 0) {
            cat_osu_clock_t ck = {1, OS_PLAY, OF_STD, (int32_t)t, (int32_t)m.beats[0].t, 1, m.beats[0].beat, 0};
            pkt(P_OSU_CLOCK, &ck, sizeof ck);
        }
        while (sent < m.n && m.o[sent].t - m.preempt <= t + 1500) {
            hobj_t *h = &m.o[sent];
            int np = h->kind == HO_SLIDER ? (h->npts + 1) / 2 : 0;
            cat_osu_objs_t b = {1, 1, {{sent, h->kind, h->col, h->spans, h->t, h->end, q(h->x), q(h->y), q(h->ex), q(h->ey), np}}};
            pkt(P_OSU_OBJ, &b, offsetof(cat_osu_objs_t, o) + sizeof b.o[0]);
            for (int off = 0; off < np; off += OSU_PTS) {
                cat_osu_path_t p = {1, sent, off, 0};
                for (; p.n < OSU_PTS && off + p.n < np; p.n++) {
                    int k = (off + p.n) * 2;
                    if (k >= h->npts || off + p.n == np - 1)
                        k = h->npts - 1;
                    p.p[p.n][0] = q(h->pts[k].x), p.p[p.n][1] = q(h->pts[k].y);
                }
                pkt(P_OSU_PATH, &p, offsetof(cat_osu_path_t, p) + p.n * 4);
            }
            sent++;
        }
        while (judged < m.n && m.o[judged].t <= t) {
            if (m.o[judged].kind != HO_SPINNER) {
                int r = judged % 23 == 7 ? OE_MISS : judged % 11 == 3 ? OE_100 : judged % 17 == 5 ? OE_50 : OE_300;
                cat_osu_evt_t e = {1, r, judged, 0};
                pkt(P_OSU_EVT, &e, sizeof e);
            }
            judged++;
        }
        int i = 0;
        while (i < m.n && m.o[i].end < t)
            i++;
        float cx = 256, cy = 192;
        if (i < m.n) {
            hobj_t *h = &m.o[i];
            if (t >= h->t && h->kind == HO_SLIDER && h->npts > 1) {
                double p = (t - h->t) / fmax(1, h->end - h->t) * h->spans;
                int sp = (int)p;
                double fr2 = p - sp;
                if (sp & 1)
                    fr2 = 1 - fr2;
                int k = fr2 * (h->npts - 1);
                cx = h->x + h->pts[k].x, cy = h->y + h->pts[k].y;
            } else if (i > 0 && t < h->t) {
                hobj_t *g = &m.o[i - 1];
                double f = fmin(1, fmax(0, (t - g->end) / fmax(1, h->t - g->end)));
                f = f * f * (3 - 2 * f);
                cx = g->ex + (h->x - g->ex) * f, cy = g->ey + (h->y - g->ey) * f;
            } else
                cx = h->x, cy = h->y;
        }
        float u = (cx - 256) / 512 * 0.6f + 0.5f, vv = (cy + 8 - 192) / 384 * 0.8f + 0.5f;
        cat_osu_cur_t cu = {q(cx), q(cy), u * 65535, vv * 65535, OC_NEAR | OC_FOCUS};
        pkt(P_OSU_CUR, &cu, sizeof cu);
        theme_step(DT);
        anim_step();
        draw_cat(fb, anim_pose());
        struct timespec a, b;
        clock_gettime(CLOCK_MONOTONIC, &a);
        osu_draw(fb);
        clock_gettime(CLOCK_MONOTONIC, &b);
        double us = (b.tv_sec - a.tv_sec) * 1e6 + (b.tv_nsec - a.tv_nsec) / 1e3;
        prof += us, profmax = fmax(profmax, us);
        if (every && fr % every == 0) {
            char p[600];
            snprintf(p, sizeof p, "%s/f%05d.png", v[6], fr);
            png(p, fb);
        }
    }
    printf("osu_draw x86 avg %.1f max %.1f us\n", prof / frames, profmax);
}
