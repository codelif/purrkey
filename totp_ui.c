#include <stdio.h>
#include <string.h>

#include "cat.h"
#include "crypto.h"
#include "link.h"
#include "pico/time.h"
#include "render.h"
#include "theme.h"
#include "totp.h"

#define ROWS 8
#define ROW_H 16
#define COLS 22
#define LIST_W (5 + COLS * FONT_W + 4)
#define PANEL_X (LIST_W + 5)
#define K 3
#define IDLE_US 20000000ull
#define NOTE_US 1500000ull
#define SCROLL_PX_S 30.f
#define SCROLL_WAIT_S 1.f
#define SCROLL_GAP 30

static volatile int banner = -1;
static bool open;
static int sel, top;
static uint64_t touched, sel_at, note_at;
static const char *note;

static int lum(uint16_t c) { return ((c >> 11) & 31) * 2 * 299 + ((c >> 5) & 63) * 587 + (c & 31) * 2 * 114; }

static uint16_t ink(void) {
    static const int keys[] = {K_FUR, K_SHINE, K_MOUTH, K_PUPIL};
    uint16_t bg = pal[K_BG], best = pal[K_FUR];
    int bd = -1;
    for (unsigned i = 0; i < sizeof keys / sizeof *keys; i++) {
        int d = lum(pal[keys[i]]) - lum(bg);
        d = d < 0 ? -d : d;
        if (d > bd)
            bd = d, best = pal[keys[i]];
    }
    return best;
}

static int nth(int n) {
    totp_rec_t r;
    for (int i = 0; i < TOTP_SLOTS; i++)
        if (totp_get(i, &r) && n-- == 0)
            return i;
    return -1;
}

static int label(const totp_rec_t *r, char *s) {
    int n = 0;
    if (r->issuer_len) {
        memcpy(s, r->issuer, r->issuer_len), n = r->issuer_len;
        if (r->name_len)
            s[n++] = ':', s[n++] = ' ';
    }
    memcpy(s + n, r->name, r->name_len);
    return n + r->name_len;
}

void totp_ui_banner(int idx) { banner = idx; }

int totp_ui_banner_idx(void) { return banner; }

void totp_ui_touch(void) { touched = time_us_64(); }

void totp_ui_open(int idx) {
    int n = totp_count();
    sel = 0;
    for (int k = 0; idx >= 0 && k < n; k++)
        if (nth(k) == idx)
            sel = k;
    top = sel < ROWS ? 0 : sel - ROWS + 1;
    open = true;
    note = NULL;
    sel_at = time_us_64();
    totp_ui_touch();
}

void totp_ui_close(bool wiggle) {
    if (open && wiggle)
        anim_double();
    open = false;
}

bool totp_ui_active(void) { return open; }

void totp_ui_step(void) {
    int n = totp_count();
    if (!n)
        return;
    sel = (sel + 1) % n;
    if (sel < top)
        top = sel;
    if (sel >= top + ROWS)
        top = sel - ROWS + 1;
    sel_at = time_us_64();
}

void totp_ui_pick(void) {
    totp_rec_t r;
    int64_t now;
    note_at = time_us_64();
    if (!totp_get(nth(sel), &r))
        return;
    if (!totp_time(&now)) {
        note = "no time";
        return;
    }
    if (!link_host()) {
        note = "no host";
        return;
    }
    int left;
    cat_to_value_t v = {totp_code(&r, now, &left), r.digits ? r.digits : 6, 0};
    v.left_s = left;
    cr_wipe(&r, sizeof r);
    link_send(P_TO_PUSH, &v, sizeof v);
    cr_wipe(&v, sizeof v);
    note = "copied";
}

void totp_ui_poll(void) {
    if (open && time_us_64() - touched > IDLE_US)
        totp_ui_close(true);
}

static void clock_icon(uint16_t *f, float cx, float cy, uint16_t c, uint16_t bg) {
    ell_t o = {cx, cy, 20, 20}, i = {cx, cy, 16, 16};
    r_ellipse(f, &o, NULL, c, 1);
    r_ellipse(f, &i, NULL, bg, 1);
    poly_t h = {.n = 3, .hw = 1.6f};
    h.p[0][0] = cx, h.p[0][1] = cy - 10;
    h.p[1][0] = cx, h.p[1][1] = cy;
    h.p[2][0] = cx + 7, h.p[2][1] = cy + 4;
    r_stroke(f, &h, c, 1);
}

void totp_ui_draw(uint16_t *f) {
    uint16_t bg = pal[K_BG], fg = ink(), dim = r_mix(fg, bg, 0.45f), hi = r_mix(fg, bg, 0.85f),
             rule = r_mix(fg, bg, 0.7f);
    r_clear(f, bg);
    int n = totp_count();
    if (!n) {
        r_text(f, (LCD_W - 11 * FONT_W) / 2, (LCD_H - FONT_H) / 2, "no accounts", 11, 1, 0, LCD_W, dim);
        return;
    }
    if (sel >= n)
        sel = n - 1, top = sel < ROWS ? 0 : sel - ROWS + 1;
    uint64_t now_us = time_us_64();
    char s[TOTP_ISSUER + TOTP_NAME + 2];
    totp_rec_t r;
    for (int k = 0; k < ROWS && top + k < n; k++) {
        int idx = nth(top + k), y = 3 + k * ROW_H;
        if (!totp_get(idx, &r))
            continue;
        int len = label(&r, s);
        bool on = top + k == sel;
        if (on)
            r_rect(f, 2, y - 1, LIST_W, y + 14, hi);
        if (len <= COLS) {
            r_text(f, 5, y + 1, s, len, 1, 0, LIST_W, on ? fg : dim);
        } else if (!on) {
            s[COLS - 1] = 1;
            r_text(f, 5, y + 1, s, COLS, 1, 0, LIST_W, dim);
        } else {
            float t = (now_us - sel_at) / 1e6f - SCROLL_WAIT_S;
            int span = len * FONT_W + SCROLL_GAP, off = t > 0 ? (int)(t * SCROLL_PX_S) % span : 0;
            r_text(f, 5 - off, y + 1, s, len, 1, 5, LIST_W - 2, fg);
            r_text(f, 5 - off + span, y + 1, s, len, 1, 5, LIST_W - 2, fg);
        }
    }
    r_rect(f, LIST_W + 4, 8, LIST_W + 5, LCD_H - 8, rule);

    if (!totp_get(nth(sel), &r))
        return;
    int digits = r.digits >= 6 && r.digits <= 8 ? r.digits : 6, half = (digits + 1) / 2;
    int cw = half * FONT_W * K, gh = FONT_H * K, x = PANEL_X + (LCD_W - PANEL_X - cw) / 2;
    int y = (LCD_H - (gh * 2 + 4 + 8 + 4 + 6 + FONT_H)) / 2;
    int64_t now;
    int left = 0, period = r.period ? r.period : 30;
    if (totp_time(&now)) {
        uint32_t code = totp_code(&r, now, &left);
        char d[8];
        for (int i = digits - 1; i >= 0; i--, code /= 10)
            d[i] = '0' + code % 10;
        r_text(f, x, y, d, half, K, 0, LCD_W, fg);
        r_text(f, x, y + gh + 4, d + half, digits - half, K, 0, LCD_W, fg);
        cr_wipe(d, sizeof d);
    } else {
        clock_icon(f, x + cw / 2.f, y + gh + 2, dim, bg);
    }
    cr_wipe(&r, sizeof r);
    y += gh * 2 + 4 + 8;
    float frac = left / (float)period;
    r_rect(f, x, y, x + cw, y + 4, hi);
    r_rect(f, x, y, x + (int)(cw * frac), y + 4, frac > 0.25f ? pal[K_LEAF] : pal[K_NOSE]);
    y += 4 + 6;
    if (note && now_us - note_at < NOTE_US) {
        int nl = strlen(note);
        r_text(f, x + (cw - nl * FONT_W) / 2, y, note, nl, 1, 0, LCD_W, fg);
        return;
    }
    char a[8], b[8];
    int an = snprintf(a, sizeof a, "%d/%d", sel + 1, n), bn = left ? snprintf(b, sizeof b, "%ds", left) : 0;
    r_text(f, x, y, a, an, 1, 0, LCD_W, dim);
    r_text(f, x + cw - bn * FONT_W, y, b, bn, 1, 0, LCD_W, dim);
}
