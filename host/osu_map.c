#include "osu_map.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define STACK_DIST 3.0f
#define STEP 4.0f
#define MAX_PTS 4096

typedef struct {
    double t, beat;
    bool unin, kiai;
} tp_t;

typedef struct {
    v2 *p;
    int n, cap;
} vec_t;

static void push(vec_t *v, v2 p) {
    if (v->n == v->cap) {
        int c = v->cap ? v->cap * 2 : 64;
        v2 *np = realloc(v->p, c * sizeof *np);
        if (!np)
            return;
        v->p = np, v->cap = c;
    }
    v->p[v->n++] = p;
}

static float dist(v2 a, v2 b) { return hypotf(a.x - b.x, a.y - b.y); }

static void bezier(vec_t *out, const v2 *c, int n) {
    if (n < 2) {
        if (n)
            push(out, c[0]);
        return;
    }
    float poly = 0;
    for (int i = 1; i < n; i++)
        poly += dist(c[i - 1], c[i]);
    int steps = (int)(poly / 2) + 8;
    if (steps > 2000)
        steps = 2000;
    v2 tmp[64];
    v2 *w = n <= 64 ? tmp : malloc(n * sizeof *w);
    if (!w)
        return;
    for (int s = 0; s <= steps; s++) {
        float t = (float)s / steps;
        memcpy(w, c, n * sizeof *w);
        for (int k = n - 1; k > 0; k--)
            for (int i = 0; i < k; i++)
                w[i].x += (w[i + 1].x - w[i].x) * t, w[i].y += (w[i + 1].y - w[i].y) * t;
        push(out, w[0]);
    }
    if (w != tmp)
        free(w);
}

static bool arc(vec_t *out, const v2 *c) {
    v2 a = c[0], b = c[1], d = c[2];
    float den = 2 * (a.x * (b.y - d.y) + b.x * (d.y - a.y) + d.x * (a.y - b.y));
    if (fabsf(den) < 1e-3f)
        return false;
    float aa = a.x * a.x + a.y * a.y, bb = b.x * b.x + b.y * b.y, dd = d.x * d.x + d.y * d.y;
    v2 o = {(aa * (b.y - d.y) + bb * (d.y - a.y) + dd * (a.y - b.y)) / den,
            (aa * (d.x - b.x) + bb * (a.x - d.x) + dd * (b.x - a.x)) / den};
    float r = dist(a, o), t0 = atan2f(a.y - o.y, a.x - o.x), t1 = atan2f(d.y - o.y, d.x - o.x);
    float cross = (b.x - a.x) * (d.y - a.y) - (b.y - a.y) * (d.x - a.x);
    float span = t1 - t0;
    if (cross < 0) {
        while (span > 0)
            span -= 2 * (float)M_PI;
    } else {
        while (span < 0)
            span += 2 * (float)M_PI;
    }
    int steps = (int)(fabsf(span) * r / 2) + 8;
    for (int s = 0; s <= steps; s++) {
        float t = t0 + span * s / steps;
        push(out, (v2){o.x + r * cosf(t), o.y + r * sinf(t)});
    }
    return true;
}

static void catmull(vec_t *out, const v2 *c, int n) {
    for (int i = 0; i < n - 1; i++) {
        v2 p0 = i ? c[i - 1] : c[i], p1 = c[i], p2 = c[i + 1];
        v2 p3 = i + 2 < n ? c[i + 2] : (v2){p2.x + (p2.x - p1.x), p2.y + (p2.y - p1.y)};
        for (int s = 0; s < 50; s++) {
            float t = s / 50.0f, t2 = t * t, t3 = t2 * t;
            push(out, (v2){0.5f * (2 * p1.x + (-p0.x + p2.x) * t + (2 * p0.x - 5 * p1.x + 4 * p2.x - p3.x) * t2 +
                                   (-p0.x + 3 * p1.x - 3 * p2.x + p3.x) * t3),
                           0.5f * (2 * p1.y + (-p0.y + p2.y) * t + (2 * p0.y - 5 * p1.y + 4 * p2.y - p3.y) * t2 +
                                   (-p0.y + 3 * p1.y - 3 * p2.y + p3.y) * t3)});
        }
    }
    if (n)
        push(out, c[n - 1]);
}

static void segment(vec_t *out, char type, const v2 *c, int n) {
    if (type == 'L') {
        for (int i = 0; i < n; i++)
            push(out, c[i]);
    } else if (type == 'P' && n == 3 && arc(out, c)) {
    } else if (type == 'C') {
        catmull(out, c, n);
    } else {
        bezier(out, c, n);
    }
}

// clamps or extends to the slider's pixel length, then resamples at even arclength steps
static void finish_path(hobj_t *o, vec_t *raw, float len) {
    if (raw->n < 2 || len <= 0) {
        o->pts = malloc(sizeof(v2)), o->npts = 1;
        if (o->pts)
            o->pts[0] = (v2){0, 0};
        return;
    }
    float total = 0;
    for (int i = 1; i < raw->n; i++)
        total += dist(raw->p[i - 1], raw->p[i]);
    if (total < len) {
        v2 a = raw->p[raw->n - 2], b = raw->p[raw->n - 1];
        float d = dist(a, b);
        if (d > 0)
            push(raw, (v2){b.x + (b.x - a.x) / d * (len - total), b.y + (b.y - a.y) / d * (len - total)});
    }
    float step = len / STEP > MAX_PTS - 1 ? len / (MAX_PTS - 1) : STEP;
    int n = (int)ceilf(len / step) + 1;
    o->pts = malloc(n * sizeof(v2));
    if (!o->pts)
        return;
    int seg = 1;
    float acc = 0, segl = dist(raw->p[0], raw->p[1]);
    for (int k = 0; k < n; k++) {
        float want = k == n - 1 ? len : k * step;
        while (seg < raw->n - 1 && acc + segl < want)
            acc += segl, seg++, segl = dist(raw->p[seg - 1], raw->p[seg]);
        float f = segl > 0 ? (want - acc) / segl : 0;
        if (f > 1)
            f = 1;
        v2 a = raw->p[seg - 1], b = raw->p[seg];
        o->pts[k] = (v2){a.x + (b.x - a.x) * f, a.y + (b.y - a.y) * f};
    }
    o->npts = n;
}

static void parse_path(hobj_t *o, char *spec, float len) {
    vec_t ctl = {0}, raw = {0};
    char type = 'B', next = 'B';
    push(&ctl, (v2){0, 0});
    for (char *tok = strtok(spec, "|"); tok; tok = strtok(NULL, "|")) {
        if (isalpha((unsigned char)tok[0]) && !strchr(tok, ':')) {
            next = toupper((unsigned char)tok[0]);
            if (ctl.n == 1 && raw.n == 0)
                type = next;
            else if (ctl.n > 1) {
                segment(&raw, type, ctl.p, ctl.n);
                v2 last = ctl.p[ctl.n - 1];
                ctl.n = 0;
                push(&ctl, last);
                type = next;
            }
            continue;
        }
        float x, y;
        if (sscanf(tok, "%f:%f", &x, &y) != 2)
            continue;
        v2 p = {x - o->x, y - o->y};
        if (ctl.n && ctl.p[ctl.n - 1].x == p.x && ctl.p[ctl.n - 1].y == p.y && type == 'B') {
            segment(&raw, type, ctl.p, ctl.n);
            ctl.n = 0;
        }
        push(&ctl, p);
    }
    segment(&raw, type, ctl.p, ctl.n);
    vec_t dedup = {0};
    for (int i = 0; i < raw.n; i++)
        if (!dedup.n || dist(dedup.p[dedup.n - 1], raw.p[i]) > 1e-4f)
            push(&dedup, raw.p[i]);
    finish_path(o, &dedup, len);
    free(ctl.p), free(raw.p), free(dedup.p);
}

static v2 end_pos(const hobj_t *o) {
    if (o->kind != HO_SLIDER || !o->pts)
        return (v2){o->x, o->y};
    v2 e = o->spans % 2 ? o->pts[o->npts - 1] : o->pts[0];
    return (v2){o->x + e.x, o->y + e.y};
}

// lazer's OsuBeatmapProcessor.applyStacking (beatmap version >= 6)
static void stack(omap_t *m, float leniency) {
    hobj_t *h = m->o;
    int n = m->n, ext_end = n - 1;
    float thresh = m->preempt * leniency;
    for (int i = n - 1; i >= 0; i--) {
        int base = i;
        for (int k = base + 1; k < n; k++) {
            if (h[base].kind == HO_SPINNER)
                break;
            if (h[k].kind == HO_SPINNER)
                continue;
            if (h[k].t - h[base].end > thresh)
                break;
            v2 bp = {h[base].x, h[base].y}, kp = {h[k].x, h[k].y};
            if (dist(bp, kp) < STACK_DIST || (h[base].kind == HO_SLIDER && dist(end_pos(&h[base]), kp) < STACK_DIST)) {
                base = k;
                h[k].stack = 0;
            }
        }
        if (base > ext_end) {
            ext_end = base;
            if (ext_end == n - 1)
                break;
        }
    }
    int ext_start = 0;
    for (int i = ext_end; i > 0; i--) {
        int k = i;
        hobj_t *oi = &h[i];
        if (oi->stack || oi->kind == HO_SPINNER)
            continue;
        if (oi->kind == HO_CIRCLE) {
            while (--k >= 0) {
                hobj_t *ok = &h[k];
                if (ok->kind == HO_SPINNER)
                    continue;
                if (oi->t - ok->end > thresh)
                    break;
                if (k < ext_start) {
                    ok->stack = 0;
                    ext_start = k;
                }
                v2 ip = {oi->x, oi->y};
                if (ok->kind == HO_SLIDER && dist(end_pos(ok), ip) < STACK_DIST) {
                    int off = oi->stack - ok->stack + 1;
                    for (int j = k + 1; j <= i; j++)
                        if (dist(end_pos(ok), (v2){h[j].x, h[j].y}) < STACK_DIST)
                            h[j].stack -= off;
                    break;
                }
                if (dist((v2){ok->x, ok->y}, ip) < STACK_DIST) {
                    ok->stack = oi->stack + 1;
                    oi = ok;
                }
            }
        } else if (oi->kind == HO_SLIDER) {
            while (--k >= 0) {
                hobj_t *ok = &h[k];
                if (ok->kind == HO_SPINNER)
                    continue;
                if (oi->t - ok->t > thresh)
                    break;
                if (dist(end_pos(ok), (v2){oi->x, oi->y}) < STACK_DIST) {
                    ok->stack = oi->stack + 1;
                    oi = ok;
                }
            }
        }
    }
}

static const tp_t *timing_at(const tp_t *tp, int n, double t, bool unin) {
    const tp_t *r = NULL;
    for (int i = 0; i < n; i++) {
        if (tp[i].t > t + 1e-6 && r)
            break;
        if (tp[i].unin == unin && (tp[i].t <= t + 1e-6 || !r))
            r = &tp[i];
    }
    return r;
}

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

int omap_load(omap_t *m, const char *path, bool hr, bool ez) {
    memset(m, 0, sizeof *m);
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    char line[8192], sect[32] = "";
    float leniency = 0.7f, smult = 1.4f;
    bool have_ar = false;
    tp_t *tp = NULL;
    int ntp = 0, cap_tp = 0, cap_o = 0, cap_b = 0;
    struct {
        int idx;
        uint8_t c[3];
    } cols[8];
    int ncols = 0;
    m->cs = 5, m->od = 5;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *fmt = strstr(line, "osu file format v");
        if (fmt && fmt - line <= 3)
            m->version = atoi(fmt + 17);
        if (line[0] == '[') {
            snprintf(sect, sizeof sect, "%.*s", (int)strcspn(line + 1, "]"), line + 1);
            continue;
        }
        if (!line[0] || !strncmp(line, "//", 2))
            continue;
        char *colon = strchr(line, ':');
        float v = colon ? strtof(colon + 1, NULL) : 0;
        if (!strcmp(sect, "General") && colon && !strncmp(line, "StackLeniency", 13))
            leniency = v;
        else if (!strcmp(sect, "Difficulty") && colon) {
            if (!strncmp(line, "CircleSize", 10))
                m->cs = v;
            else if (!strncmp(line, "OverallDifficulty", 17))
                m->od = v;
            else if (!strncmp(line, "ApproachRate", 12))
                m->ar = v, have_ar = true;
            else if (!strncmp(line, "SliderMultiplier", 16))
                smult = v;
        } else if (!strcmp(sect, "Colours") && colon && !strncmp(line, "Combo", 5) && ncols < 8) {
            int r, g, b;
            if (sscanf(colon + 1, " %d , %d , %d", &r, &g, &b) == 3) {
                cols[ncols].idx = atoi(line + 5);
                cols[ncols].c[0] = r, cols[ncols].c[1] = g, cols[ncols].c[2] = b;
                ncols++;
            }
        } else if (!strcmp(sect, "Events")) {
            int a, b;
            if ((line[0] == '2' && sscanf(line, "2,%d,%d", &a, &b) == 2) || sscanf(line, "Break,%d,%d", &a, &b) == 2) {
                if (m->nbrk == cap_b) {
                    cap_b = cap_b ? cap_b * 2 : 8;
                    void *nb = realloc(m->brk, cap_b * sizeof *m->brk);
                    if (!nb)
                        continue;
                    m->brk = nb;
                }
                m->brk[m->nbrk][0] = a, m->brk[m->nbrk][1] = b, m->nbrk++;
            }
        } else if (!strcmp(sect, "TimingPoints")) {
            double t, bl;
            int meter = 4, ss = 0, si = 0, vol = 100, unin = 1, fx = 0;
            if (sscanf(line, "%lf,%lf,%d,%d,%d,%d,%d,%d", &t, &bl, &meter, &ss, &si, &vol, &unin, &fx) < 2)
                continue;
            if (ntp == cap_tp) {
                cap_tp = cap_tp ? cap_tp * 2 : 64;
                tp_t *nt = realloc(tp, cap_tp * sizeof *nt);
                if (!nt)
                    continue;
                tp = nt;
            }
            tp[ntp++] = (tp_t){t, bl, unin != 0 && bl > 0, (fx & 1) != 0};
        } else if (!strcmp(sect, "HitObjects")) {
            float x, y;
            int t, type, hs, off = 0;
            if (sscanf(line, "%f,%f,%d,%d,%d,%n", &x, &y, &t, &type, &hs, &off) < 5)
                continue;
            if (m->n == cap_o) {
                cap_o = cap_o ? cap_o * 2 : 256;
                hobj_t *no = realloc(m->o, cap_o * sizeof *no);
                if (!no)
                    continue;
                m->o = no;
            }
            hobj_t *o = &m->o[m->n];
            memset(o, 0, sizeof *o);
            o->x = x, o->y = y, o->t = o->end = t, o->spans = 1;
            o->combo = type;
            char *rest = off ? line + off : NULL;
            if (type & 2) {
                o->kind = HO_SLIDER;
                char *spec = rest, *f2 = spec ? strchr(spec, ',') : NULL;
                if (!f2)
                    continue;
                *f2++ = 0;
                int spans = atoi(f2);
                char *f3 = strchr(f2, ',');
                float len = f3 ? strtof(f3 + 1, NULL) : 0;
                o->spans = spans > 0 ? spans : 1;
                o->end = (int)(len * 1000);
                parse_path(o, spec, len);
            } else if (type & 8) {
                o->kind = HO_SPINNER;
                o->end = rest ? atoi(rest) : t;
            } else {
                o->kind = HO_CIRCLE;
            }
            m->n++;
        }
    }
    fclose(f);
    // lazer shifts everything in pre-v5 maps by 24 ms
    if (m->version < 5) {
        for (int i = 0; i < m->n; i++)
            m->o[i].t += 24, m->o[i].end += m->o[i].kind == HO_SLIDER ? 0 : 24;
        for (int i = 0; i < ntp; i++)
            tp[i].t += 24;
        for (int i = 0; i < m->nbrk; i++)
            m->brk[i][0] += 24, m->brk[i][1] += 24;
    }
    if (!have_ar)
        m->ar = m->od;
    if (hr)
        m->cs = fminf(m->cs * 1.3f, 10), m->ar = fminf(m->ar * 1.4f, 10), m->od = fminf(m->od * 1.4f, 10);
    if (ez)
        m->cs *= 0.5f, m->ar *= 0.5f, m->od *= 0.5f;
    m->preempt = m->ar < 5 ? 1200 + 600 * (5 - m->ar) / 5 : 1200 - 750 * (m->ar - 5) / 5;
    m->fadein = 400 * fminf(1, m->preempt / 450);
    m->radius = 54.4f - 4.48f * m->cs;
    for (int i = 0; i < ncols; i++)
        for (int k = i + 1; k < ncols; k++)
            if (cols[k].idx < cols[i].idx) {
                __typeof__(cols[0]) t = cols[i];
                cols[i] = cols[k], cols[k] = t;
            }
    for (int i = 0; i < ncols; i++)
        memcpy(m->col[i], cols[i].c, 3);
    m->ncol = ncols;
    int ci = 0, cio = 0;
    for (int i = 0; i < m->n; i++) {
        hobj_t *o = &m->o[i];
        int type = o->combo;
        if (o->kind != HO_SPINNER && (type & 4 || !i || m->o[i - 1].kind == HO_SPINNER)) {
            ci++;
            cio += 1 + (type & 4 ? (type >> 4) & 7 : 0);
        }
        o->combo = ci, o->combo_off = cio;
        if (o->kind == HO_SLIDER) {
            const tp_t *u = timing_at(tp, ntp, o->t, true), *inh = timing_at(tp, ntp, o->t, false);
            double beat = u ? u->beat : 500, sv = 1;
            if (inh && inh->t <= o->t && (!u || inh->t >= u->t) && inh->beat < 0)
                sv = clampf(-100.0 / inh->beat, 0.1f, 10);
            double len = o->end / 1000.0, vel = 100 * smult * sv / beat;
            o->end = o->t + (int)lround(o->spans * len / vel);
        }
    }
    stack(m, leniency);
    float scale = (1 - 0.7f * (m->cs - 5) / 5) / 2;
    for (int i = 0; i < m->n; i++) {
        hobj_t *o = &m->o[i];
        v2 e = end_pos(o);
        float so = o->stack * scale * -6.4f;
        o->ex = e.x, o->ey = e.y;
        if (hr) {
            o->y = 384 - o->y, o->ey = 384 - o->ey;
            for (int k = 0; k < o->npts; k++)
                o->pts[k].y = -o->pts[k].y;
        }
        o->x += so, o->y += so, o->ex += so, o->ey += so;
    }
    for (int i = 0; i < ntp; i++)
        if (tp[i].unin) {
            beat_t *nb = realloc(m->beats, (m->nbeats + 1) * sizeof *nb);
            if (!nb)
                break;
            m->beats = nb;
            m->beats[m->nbeats++] = (beat_t){tp[i].t, tp[i].beat, false};
        }
    for (int i = 0; i < m->nbeats; i++) {
        const tp_t *k = timing_at(tp, ntp, m->beats[i].t, false);
        m->beats[i].kiai = k && k->kiai;
    }
    free(tp);
    return m->n ? 0 : -1;
}

void omap_free(omap_t *m) {
    for (int i = 0; i < m->n; i++)
        free(m->o[i].pts);
    free(m->o), free(m->beats), free(m->brk);
    memset(m, 0, sizeof *m);
}

static const uint8_t argon[6][3] = {{241, 116, 0}, {0, 241, 53}, {0, 82, 241}, {241, 0, 0}, {232, 235, 0}, {92, 0, 241}};
static const uint8_t legacy[4][3] = {{255, 192, 0}, {0, 202, 0}, {18, 124, 255}, {242, 24, 57}};

static float lin(float c) { return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f); }
static float srgb(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * powf(c, 1 / 2.4f) - 0.055f; }

// osu.Game.Graphics.HSPAColour round trip with P forced to 0.6
static void hspa_p(const float in[3], float p, float out[3]) {
    const float pr = 0.299f, pg = 0.587f, pb = 0.114f;
    float r = in[0], g = in[1], b = in[2], h = 0, s = 0;
    if (r == g && r == b) {
        out[0] = out[1] = out[2] = p;
        return;
    }
    if (r >= g && r >= b) {
        if (b >= g)
            h = 1 - (b - g) / (r - g) / 6, s = 1 - g / r;
        else
            h = (g - b) / (r - b) / 6, s = 1 - b / r;
    } else if (g >= r && g >= b) {
        if (r >= b)
            h = 2.f / 6 - (r - b) / (g - b) / 6, s = 1 - b / g;
        else
            h = 2.f / 6 + (b - r) / (g - r) / 6, s = 1 - r / g;
    } else {
        if (g >= r)
            h = 4.f / 6 - (g - r) / (b - r) / 6, s = 1 - r / b;
        else
            h = 4.f / 6 + (r - g) / (b - g) / 6, s = 1 - g / b;
    }
    float mm = 1 - s, R = 0, G = 0, B = 0;
    int sec = h < 1.f / 6 ? 0 : h < 2.f / 6 ? 1 : h < 3.f / 6 ? 2 : h < 4.f / 6 ? 3 : h < 5.f / 6 ? 4 : 5;
    float k = sec % 2 ? 6 * (-h + (sec + 1) / 6.f) : 6 * (h - sec / 6.f);
    // per sector: [max, min, mid] channel and the weights in that order
    static const int ch[6][3] = {{0, 2, 1}, {1, 2, 0}, {1, 0, 2}, {2, 0, 1}, {2, 1, 0}, {0, 1, 2}};
    float w[3] = {pr, pg, pb}, c[3];
    const int *o = ch[sec];
    if (mm > 0) {
        float part = 1 + k * (1 / mm - 1);
        c[o[1]] = p / sqrtf(w[o[0]] / mm / mm + w[o[2]] * part * part + w[o[1]]);
        c[o[0]] = c[o[1]] / mm;
        c[o[2]] = c[o[1]] + k * (c[o[0]] - c[o[1]]);
    } else {
        c[o[0]] = sqrtf(p * p / (w[o[0]] + w[o[2]] * k * k));
        c[o[2]] = c[o[0]] * k;
        c[o[1]] = 0;
    }
    R = c[0], G = c[1], B = c[2];
    out[0] = R, out[1] = G, out[2] = B;
}

static void ini_str(const char *path, const char *key, char *out, size_t n) {
    out[0] = 0;
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char line[512];
    size_t k = strlen(key);
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, key, k) && (line[k] == ' ' || line[k] == '=')) {
            char *v = strchr(line, '=');
            if (v) {
                v += strspn(v + 1, " ") + 1;
                v[strcspn(v, "\r\n")] = 0;
                snprintf(out, n, "%s", v);
            }
            break;
        }
    fclose(f);
}

int omap_colours(omap_t *m, const char *game_ini) {
    char skin[64], bcol[16], amt[32];
    ini_str(game_ini, "Skin", skin, sizeof skin);
    ini_str(game_ini, "BeatmapColours", bcol, sizeof bcol);
    ini_str(game_ini, "ComboColourNormalisationAmount", amt, sizeof amt);
    bool use_map = m->ncol && strcasecmp(bcol, "False");
    int known = 1;
    if (use_map) {
        m->pal_n = m->ncol;
        memcpy(m->pal, m->col, sizeof m->pal);
    } else if (!strncasecmp(skin, "cffa69de", 8) || !strncasecmp(skin, "9fc9cf5d", 8)) {
        m->pal_n = 6;
        memcpy(m->pal, argon, sizeof argon);
    } else {
        known = !strncasecmp(skin, "2991cfd8", 8) || !strncasecmp(skin, "81f02cd3", 8) || !skin[0];
        m->pal_n = 4;
        memcpy(m->pal, legacy, sizeof legacy);
    }
    float a = fabsf(amt[0] ? strtof(amt, NULL) : 0.2f);
    if (a > 1)
        a = 1;
    for (int i = 0; i < m->pal_n && a > 0; i++) {
        float c[3], t[3];
        for (int k = 0; k < 3; k++)
            c[k] = m->pal[i][k] / 255.f;
        hspa_p(c, 0.6f, t);
        for (int k = 0; k < 3; k++) {
            float v = srgb(lin(c[k]) + a * (lin(t[k]) - lin(c[k])));
            m->pal[i][k] = v <= 0 ? 0 : v >= 1 ? 255 : (uint8_t)(v * 255 + 0.5f);
        }
    }
    for (int i = 0; i < m->n; i++)
        m->o[i].col = (use_map ? m->o[i].combo_off : m->o[i].combo) % m->pal_n;
    return known;
}
