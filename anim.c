#include <math.h>
#include <string.h>

#include "cat.h"
#include "crypto.h"
#include "gfx.h"
#include "link.h"
#include "osu.h"
#include "prompt.h"
#include "theme.h"
#include "totp.h"
#include "tune.h"

#define PI 3.1415926f

static pose_t P;
static uint32_t rng;

static float rnd(void) { return (xs(&rng) >> 8) * (1.f / 16777216.f); }
static float range(float a, float b) { return a + (b - a) * rnd(); }
static float clampf(float v, float a, float b) { return v < a ? a : v > b ? b : v; }
static float ease_io(float p) {
    p = clampf(p, 0, 1);
    return p < .5f ? 4 * p * p * p : 1 - (-2 * p + 2) * (-2 * p + 2) * (-2 * p + 2) / 2;
}
static float approach(float x, float target, float rate) { return x + (target - x) * (1 - expf(-rate * DT)); }
static float pulse(float t, float in, float hold, float out) {
    if (t < 0)
        return 0;
    if (t < in)
        return ease_io(t / in);
    if (t < in + hold)
        return 1;
    return 1 - ease_io((t - in - hold) / out);
}
static void spring(float *x, float *v, float target, float w, float z) {
    *v += (-w * w * (*x - target) - 2 * z * w * *v) * DT;
    *x += *v * DT;
}

static float t;
static float head_y = 120, head_v, paw_y = 40, paw_v, paw_delay = 0.25f;
static float idle_gaze, gaze_from, gaze_to, gaze_t = 1, gaze_dur = 1, gaze_hold = 1.5f, gaze_v, gaze_yv;
static float blink_t = -1, blink_next = 2;
static bool blink_slow;
static float ear_t[2] = {9, 9}, ear_next = 4;
static float wh_t = 9, wh_next = 6;
static float yawn_t = -1, yawn_next = 12;

static cat_state_t prev;
static uint16_t have_prev;
static float bl = 90;
static float power_t = 9, pace = 1, saver, perf, shake_t = 9;
static float squint_hold, perk_hold, meter_hold, squint, meter_to, pupil = 1, unplug_t = 9;
static float flinch_t = 9, cover_t, bolt_t = 9, happy_t, ws_t, cursor_t = 99,
             keys_t = 99;
static float ws_dir, cur_gx, cur_gy;
static float bob, bob_v, last_beat = -99, beat_period = 0.5f, synth_next;
static int beat_n, tap_queue, tap_side;
static float tap_cool, tap_t[2] = {9, 9};
static float puff, sleep_amt, flat, perk, arm[2], happy, sweat_t = -1, sweat_next, zzz_next, pant;
static bool was_asleep;
static bool prompt_on;
static uint8_t res;
static bool last_indef;
static float prompt_amt, press_amt, res_t = 9, look_t, last_left = 1, twitch_next;
static float sign_r, dip_t = 9;
static int sign_idx = -1;
static int64_t sign_ctr = -1;

void anim_init(uint32_t seed) {
    rng = seed | 1;
    memset(&P, 0, sizeof P);
    theme_step(0);
}

const pose_t *anim_pose(void) { return &P; }
float anim_backlight(void) { return bl; }

void anim_pet(void) {
    happy_t = 1.6f;
    if (sleep_amt > 0.5f)
        sleep_amt = 0.4f;
}

void anim_double(void) {
    ear_t[0] = ear_t[1] = 0;
    wh_t = 0;
}

void anim_prompt(uint8_t kind) {
    prompt_on = true;
    P.icon_kind = kind;
    sign_idx = kind == PK_TOTP ? totp_ui_banner_idx() : -1;
    sign_ctr = -1;
    res = 0;
    res_t = 9;
    look_t = 0;
    head_v -= 80;
    ear_t[0] = ear_t[1] = 0;
    wh_t = 0;
    if (sleep_amt > 0.4f)
        sleep_amt = 0.4f;
}

void anim_prompt_done(uint8_t r) {
    prompt_on = false;
    res = r;
    res_t = 0;
    if (r == PR_APPROVE) {
        happy_t = 1.4f;
        head_v -= 110;
    } else if (r == PR_DECLINE) {
        shake_t = 0;
        flinch_t = 0;
    } else if (r == PR_TIMEOUT) {
        blink_t = 0;
        blink_slow = true;
    }
}

static void start_blink(bool slow) {
    blink_t = 0;
    blink_slow = slow;
}

static float blink_amt(void) {
    if (blink_t < 0)
        return 0;
    if (blink_slow)
        return pulse(blink_t, 0.5f, 0.5f, 0.6f);
    return pulse(blink_t, 0.072f, 0.027f, 0.081f);
}

static void spawn(part_t *a, float x, float y, float life, float size) {
    for (int i = 0; i < NPART; i++)
        if (a[i].life <= 0) {
            a[i] = (part_t){x, y, 0, life, size};
            return;
        }
}

static void age(part_t *a) {
    for (int i = 0; i < NPART; i++)
        if (a[i].life > 0 && (a[i].age += DT) >= a[i].life)
            a[i].life = 0;
}

static void beat(bool asleep, float tired) {
    last_beat = t;
    beat_n++;
    if (asleep) {
        ear_t[beat_n & 1] = 0;
        return;
    }
    bob_v += 70 * T(BOB_AMP) * tired;
    if ((beat_n & 3) == 0) {
        ear_t[(beat_n >> 2) & 1] = 0;
        if (rnd() < 0.6f)
            spawn(P.notes, rnd() < 0.5f ? range(28, 60) : range(180, 212), range(70, 90), 2.4f, range(0.8f, 1.2f));
    }
}

static void react(void) {
    const cat_state_t *s = &link_state;
    uint16_t h = s->have, hp = have_prev;
    bool asleep = sleep_amt > 0.5f;
    float tired = (h & H_BATTERY) && s->battery <= T(LOW_BATT) && !s->charging ? 0.5f : 1;

    if (h & H_VOLUME) {
        if ((hp & H_VOLUME) && s->volume != prev.volume) {
            perk_hold = 0.35f;
            meter_hold = 1.1f;
            if (s->volume >= T(LOUD) && s->volume > prev.volume)
                cover_t = 2.6f;
        }
        meter_to = s->volume / 100.f;
    }
    bool muted = (h & H_VOLUME) && s->muted;

    if ((h & H_BRIGHT) && (hp & H_BRIGHT) && s->bright != prev.bright)
        squint_hold = 0.3f;
    float target_bl = T(BL_IDLE);
    if (h & H_BRIGHT)
        target_bl = T(BL_MIN) + (T(BL_MAX) - T(BL_MIN)) * powf(s->bright / 100.f, T(BL_GAMMA));
    target_bl += (T(BL_SLEEP) - target_bl) * sleep_amt;
    bl = approach(bl, target_bl, 10);

    bool playing = (h & H_MUSIC) && s->playing;
    float osu_period;
    if (osu_beat(&osu_period)) {
        beat_period = osu_period;
        beat(asleep, tired);
        synth_next = t + beat_period;
    } else if (osu_active()) {
    } else if (playing) {
        if ((hp & H_MUSIC) && s->beats != prev.beats) {
            if (s->beat_ms >= 250 && s->beat_ms <= 1500)
                beat_period = s->beat_ms / 1000.f;
            beat(asleep, tired);
            synth_next = t + beat_period;
        } else if (t - last_beat > 1.5f && s->beat_ms >= 250 && s->beat_ms <= 1500 && t >= synth_next) {
            beat_period = s->beat_ms / 1000.f;
            beat(asleep, tired);
            synth_next = t + beat_period;
        }
    }

    if ((h & H_KEYS) && (hp & H_KEYS)) {
        uint16_t d = s->keys - prev.keys;
        if (d) {
            tap_queue += d;
            if (tap_queue > 4)
                tap_queue = 4;
            keys_t = 0;
        }
    }

    if ((h & H_WORKSPACE) && (hp & H_WORKSPACE) && s->workspace != prev.workspace) {
        ws_dir = s->ws_dir ? s->ws_dir : s->workspace > prev.workspace ? 1 : -1;
        ws_t = T(WS_HOLD);
    }

    if ((h & H_CURSOR) && (!(hp & H_CURSOR) || s->cur_x != prev.cur_x || s->cur_y != prev.cur_y)) {
        cur_gx = s->cur_x / 32767.5f - 1;
        cur_gy = s->cur_y / 32767.5f - 1;
        if (hp & H_CURSOR)
            cursor_t = 0;
    }

    if ((h & H_NOTES) && (hp & H_NOTES) && s->notes != prev.notes && !asleep)
        flinch_t = 0;
    P.dot = approach(P.dot, (h & H_NOTES) && s->notes_open ? 1 : 0, 8);

    if ((h & H_BATTERY) && (hp & H_BATTERY) && s->charging && !prev.charging) {
        bolt_t = 0;
        unplug_t = 9;
        perk_hold = 0.5f;
        head_v -= 60;
    }
    if ((h & H_BATTERY) && (hp & H_BATTERY) && !s->charging && prev.charging) {
        unplug_t = 0;
        bolt_t = 9;
    }
    P.unplug = pulse(unplug_t, 0.12f, 0.9f, 0.6f);
    P.unplug_k = clampf(unplug_t / 1.62f, 0, 1);

    uint8_t pw = (h & H_POWER) ? s->power : PW_UNKNOWN;
    if ((h & H_POWER) && (hp & H_POWER) && pw != prev.power && !asleep) {
        power_t = 0;
        if (pw == PW_PERFORMANCE)
            head_v -= 70;
        else if (blink_t < 0)
            start_blink(pw == PW_SAVER);
    }
    saver = approach(saver, pw == PW_SAVER ? 1 : 0, 2);
    perf = approach(perf, pw == PW_PERFORMANCE ? 1 : 0, 2);
    pace = 1 - 0.3f * saver + 0.4f * perf;
    float glyph = pulse(power_t, 0.15f, 1.3f, 0.5f);
    P.leaf = pw == PW_SAVER ? glyph : 0;
    P.flame = pw == PW_PERFORMANCE ? glyph : 0;
    P.glyph_k = clampf(power_t / 1.95f, 0, 1);

    float temp = (h & H_TEMP) ? s->temp : 0;
    bool hot = temp >= T(HOT);
    pant = approach(pant, temp >= T(PANT) && !asleep ? 1 : 0, 3);

    bool sleep = (h & H_IDLE) && (s->idle || s->suspend) && happy_t <= 0 && !prompt_on;
    sleep_amt = approach(sleep_amt, sleep ? 1 : 0, sleep ? 1.2f : 3);
    if (was_asleep && sleep_amt < 0.5f) {
        yawn_t = 0;
        head_v -= 90;
    }
    was_asleep = sleep_amt > 0.5f;

    P.mic = approach(P.mic, (h & H_MIC) && s->mic ? 1 : 0, 8);
    P.cam = approach(P.cam, (h & H_CAM) && s->cam ? 1 : 0, 8);

    bool question = playing && muted && !asleep;
    P.question = approach(P.question, question ? 1 : 0, 6);

    const prompt_view_t *pv = prompt_view();
    prompt_amt = approach(prompt_amt, prompt_on ? 1 : 0, prompt_on ? 12 : 5);
    press_amt = approach(press_amt, pv->press, pv->press ? 30 : 14);
    float hold = clampf(pv->hold, 0, 1);
    bool hurry = prompt_on && !pv->indef && pv->left < 0.25f;
    if (prompt_on) {
        last_left = clampf(pv->left, 0, 1);
        last_indef = pv->indef || pv->hold_ok;
        perk_hold = fmaxf(perk_hold, 0.1f);
        look_t += DT;
        if (hurry && t >= twitch_next) {
            ear_t[xs(&rng) & 1] = 0;
            twitch_next = t + range(0.35f, 0.7f);
        }
    }

    float flinch = pulse(flinch_t, 0.06f, 0.12f, 0.35f) * T(FLINCH);
    float flat_target = fmaxf(muted ? 1 : 0, fmaxf(flinch * 0.7f, sleep_amt * 0.3f));
    flat_target = fmaxf(flat_target, fmaxf(happy * 0.2f, P.unplug * 0.5f));
    flat_target = fmaxf(flat_target, hold * 0.75f);
    flat = approach(flat, flat_target, 9);
    perk = approach(perk, perk_hold > 0 ? 1 : 0, perk_hold > 0 ? 16 : 4);
    squint = approach(squint, squint_hold > 0 ? 1 : 0, squint_hold > 0 ? 16 : 5);
    P.meter = approach(P.meter, meter_hold > 0 ? 1 : 0, meter_hold > 0 ? 14 : 4);
    P.meter_v = P.meter < 0.01f ? meter_to : approach(P.meter_v, meter_to, 12);

    if (hot && sweat_t < 0 && t >= sweat_next) {
        sweat_t = 0;
        sweat_next = t + range(2.5f, 4.5f);
    }

    bool typing = keys_t < 0.6f;
    for (int i = 0; i < 2; i++) {
        bool cov = cover_t > 0 && !asleep && (i == 0 || !typing);
        arm[i] = approach(arm[i], cov ? 1 : 0, cov ? 9 : 6);
    }

    if (tap_queue > 0 && tap_cool <= 0 && !asleep) {
        bool snap = playing && last_beat > 0;
        float to_beat = snap ? beat_period - fmodf(t - last_beat, beat_period) : 1;
        if (!snap || to_beat < 0.03f || to_beat > 0.14f) {
            int i = tap_side;
            if (arm[i] > 0.3f)
                i = !i;
            if (arm[i] <= 0.3f) {
                tap_t[i] = 0;
                tap_side = !i;
            }
            tap_queue--;
            tap_cool = 0.075f;
        }
    }

    pupil = approach(pupil, 1 + ((h & H_BRIGHT) ? T(PUPIL_DIM) * (1 - s->bright / 100.f) : 0) + perf * 0.15f +
                                (prompt_on ? 0.45f - hold * 0.5f - (hurry ? 0.25f : 0) : 0),
                     6);
    P.pupil_w = pupil - flinch * 0.3f;
    P.sweat = sweat_t;

    float g = idle_gaze, gy = 0, og, ogy;
    if (osu_gaze(&og, &ogy))
        g = clampf(og, -1, 1), gy = clampf(ogy, -1, 1);
    else if (ws_t > 0)
        g = ws_dir;
    else if (cursor_t < T(CURSOR_HOLD))
        g = clampf(cur_gx, -1, 1), gy = clampf(cur_gy, -1, 1);
    if (prompt_on) {
        float per = hurry ? 0.55f : 1.3f;
        bool at_icon = fmodf(look_t, 2 * per) < per;
        g = at_icon ? 0.85f : 0;
        gy = at_icon ? -0.75f : 0;
    }
    if (asleep)
        g = 0, gy = 0;
    spring(&P.gaze_x, &gaze_v, g, 18, 0.9f);
    spring(&P.gaze_y, &gaze_yv, gy, 18, 0.9f);

    float lid = blink_amt();
    lid = fmaxf(lid, (1 - tired) * 0.7f);
    lid = fmaxf(lid, squint * 0.45f);
    lid = fmaxf(lid, P.unplug * 0.3f);
    lid = fmaxf(lid, saver * 0.2f);
    lid = fmaxf(lid, arm[0] * arm[1] * 0.5f);
    lid = fmaxf(lid, sleep_amt);
    lid = fmaxf(lid, hold * 0.35f);
    float m = pulse(yawn_t, 0.5f, 0.9f, 0.5f);
    lid = fmaxf(lid, clampf(m * 1.2f, 0, 1));
    happy = approach(happy, happy_t > 0 ? 1 : 0, 10);

    float breath = sinf(t * 2 * PI / (3.8f + sleep_amt * 1.6f + saver * 1.2f - perf * 0.8f));
    float s_amt = clampf(-head_v * 0.0006f, -0.12f, 0.12f);
    puff = approach(puff, hot ? 0.035f : 0, 2);
    P.sy = (1 + s_amt + (0.008f + 0.006f * sleep_amt) * breath + puff) * (1 - 0.09f * press_amt);
    P.sx = (1 - 0.7f * s_amt + puff) * (1 + 0.06f * press_amt);

    float purr = happy * 0.9f * sinf(t * 58);
    float shake = expf(-shake_t * 4.5f) * sinf(shake_t * 46);
    P.hx = 120 + P.gaze_x * 3 + purr + shake * 3;
    P.hy = HEAD_Y + head_y - m * 3 + (0.5f + sleep_amt) * breath + bob + flinch * 5 + P.unplug * 3 + sleep_amt * T(SINK) +
           press_amt * 6;
    P.face = P.gaze_x * 5;
    P.tilt = approach(P.tilt, P.question * 0.16f + (ws_t > 0 ? ws_dir * 0.05f : 0), 6) + shake * 0.012f;

    P.lid = lid;
    P.happy = happy;
    P.yawn = m;
    P.pant = pant * (0.32f + 0.14f * sinf(t * 2 * PI * (playing ? 1 / beat_period : 3)));
    P.blush = 0.45f + happy * 0.35f;

    for (int i = 0; i < 2; i++) {
        float sg = i ? 1 : -1;
        float twitch = 0.32f * expf(-ear_t[i] * 7) * sinf(ear_t[i] * 28);
        float a = twitch + m * 0.18f - fmaxf(perk, perf * 0.35f) * 0.16f - ((h & H_MIC) && s->mic ? 0.08f : 0) + flat * 0.85f;
        P.ear[i] = sg * a;
    }
    P.ear_flat = flat;

    for (int i = 0; i < 2; i++) {
        float sg = i ? 1 : -1;
        P.paw_x[i] = 120 + sg * 36 + P.gaze_x * 2;
        P.paw_y[i] = 131 + paw_y - 7 * T(TAP_AMP) * pulse(tap_t[i], 0.05f, 0.f, 0.09f) + sleep_amt * 3 + press_amt * 3;
        P.arm[i] = arm[i];
    }

    float shimmer = playing ? s->level / 255.f * 0.06f * sinf(t * 41) : 0;
    P.whisker = 0.10f * expf(-wh_t * 5) * sinf(wh_t * 38) + m * 0.12f + shimmer + pant * 0.05f;

    P.bolt = pulse(bolt_t, 0.1f, 1.6f, 0.4f);

    float bob_i = 1.5f * sinf(t * 3.2f);
    P.res = res;
    P.check = 0;
    P.icon_grey = 0;
    P.bar_shim = 0;
    P.shim_x = 0.5f - 0.5f * cosf(t * 2 * PI / 1.8f);
    if (prompt_on || res_t > 1.2f) {
        P.bar = prompt_amt;
        P.bar_left = pv->hold_ok ? hold : last_left;
        P.bar_tint = pv->hold_ok ? (P.icon_kind == PK_RESET || P.icon_kind == PK_IMPORT) : hold;
        P.bar_shim = pv->indef || pv->hold_ok ? 1 - clampf(hold * 4, 0, 1) : 0;
        P.icon = prompt_amt;
        P.icon_dy = bob_i;
    } else if (res == PR_APPROVE) {
        float k = clampf(res_t / 0.6f, 0, 1);
        P.bar = pulse(res_t, 0.01f, 0.3f, 0.45f);
        P.bar_left = last_left + (1 - last_left) * ease_io(res_t / 0.2f);
        P.bar_tint = 0;
        P.icon = 1 - k;
        P.icon_dy = bob_i - 18 * ease_io(k);
        P.check = pulse(res_t, 0.08f, 0.4f, 0.4f);
    } else if (res == PR_DECLINE) {
        float k = clampf(res_t / 0.6f, 0, 1);
        P.bar = pulse(res_t, 0.01f, 0.25f, 0.4f);
        P.bar_left = last_left * (1 - ease_io(res_t / 0.3f));
        P.icon = 1 - k;
        P.icon_dy = bob_i + 20 * k * k;
    } else {
        float k = clampf(res_t / 0.9f, 0, 1);
        P.bar = prompt_amt;
        P.bar_left = res == PR_TIMEOUT ? 0 : last_left;
        P.bar_shim = last_indef;
        P.icon = 1 - k;
        P.icon_dy = bob_i + 4 * k;
        P.icon_grey = res == PR_TIMEOUT ? clampf(res_t / 0.25f, 0, 1) : 0;
    }

    totp_rec_t tr;
    int64_t now_ms;
    bool have = sign_idx >= 0 && totp_get(sign_idx, &tr) && totp_time(&now_ms);
    bool up = have && (prompt_on ? P.icon_kind == PK_TOTP : res == PR_APPROVE && res_t < 0.75f);
    sign_r = approach(sign_r, up ? 1 : 0, up ? 9 : 7);
    P.sign = 0;
    if (have && sign_r > 0.01f) {
        int64_t per = (tr.period ? tr.period : 30) * 1000ll;
        cr_wipe(&tr, sizeof tr);
        // dip starts 250 ms early so the swap at the bottom lands on the rollover
        if (sign_ctr < 0)
            sign_ctr = now_ms / per, dip_t = 9;
        else if (dip_t >= 0.5f && (sign_ctr + 1) * per - now_ms <= 250)
            dip_t = 0;
        if (dip_t < 0.5f) {
            dip_t += DT;
            if (dip_t >= 0.25f)
                sign_ctr = (now_ms + 100) / per;
        }
        float e = ease_io(sign_r) * (1 - (dip_t < 0.5f ? pulse(dip_t, 0.22f, 0.06f, 0.22f) : 0));
        P.sign = e;
        P.sign_y = SIGN_Y + (1 - e) * 62;
        P.sign_idx = sign_idx;
        P.sign_ms = sign_ctr * per;
        P.sign_left = clampf(((sign_ctr + 1) * per - now_ms) / (float)per, 0, 1);
        P.hy -= 34 * e;
        P.sx *= 1 - 0.18f * e;
        P.sy *= 1 - 0.18f * e;
        float w = clampf(sign_r * 1.5f, 0, 1);
        for (int i = 0; i < 2; i++) {
            P.paw_x[i] += ((i ? SIGN_X1 + 2 : SIGN_X0 - 2) - P.paw_x[i]) * w;
            P.paw_y[i] += (P.sign_y + 12 - P.paw_y[i]) * w;
        }
        P.icon *= 1 - ease_io(sign_r);
    } else {
        cr_wipe(&tr, sizeof tr);
    }

    if (sleep_amt > 0.6f && t >= zzz_next) {
        spawn(P.z, 168, P.hy - 52, 2.6f, 1);
        zzz_next = t + 1.1f;
    }

    prev = *s;
    have_prev = h;
}

static void idle(void) {
    bool asleep = sleep_amt > 0.5f;
    float dt = DT * pace;

    if (gaze_t < gaze_dur) {
        gaze_t += dt;
        idle_gaze = gaze_from + (gaze_to - gaze_from) * ease_io(gaze_t / gaze_dur);
    } else if ((gaze_hold -= dt) <= 0) {
        static const float spots[] = {-1, -0.55f, 0, 0, 0.55f, 1};
        float to;
        do
            to = spots[xs(&rng) % 6];
        while (to == gaze_to);
        gaze_from = idle_gaze;
        gaze_to = to;
        gaze_t = 0;
        gaze_dur = range(0.3f, 0.55f);
        gaze_hold = range(T(GLANCE_MIN), T(GLANCE_MAX));
        if (rnd() < 0.4f && blink_t < 0 && yawn_t < 0)
            start_blink(false);
    }

    if (blink_t >= 0) {
        blink_t += DT;
        if (blink_t > (blink_slow ? 1.6f : 0.18f)) {
            blink_t = -1;
            if (!blink_slow && rnd() < 0.15f)
                blink_next = 0.12f;
        }
    } else if ((blink_next -= dt) <= 0 && yawn_t < 0 && !asleep) {
        start_blink(rnd() < 0.12f);
        blink_next = range(T(BLINK_MIN), T(BLINK_MAX));
    }

    if ((ear_next -= dt) <= 0) {
        int i = xs(&rng) & 1;
        ear_t[i] = 0;
        if (rnd() < 0.2f)
            ear_t[!i] = 0;
        ear_next = range(3, 9) * (asleep ? 2.5f : 1);
    }

    if ((wh_next -= dt) <= 0 && !asleep) {
        wh_t = 0;
        wh_next = range(4, 10);
    }

    if (yawn_t >= 0) {
        yawn_t += DT;
        if (yawn_t > 1.9f) {
            yawn_t = -1;
            wh_t = 0;
        }
    } else if ((yawn_next -= dt) <= 0 && blink_t < 0 && !asleep) {
        yawn_t = 0;
        yawn_next = range(T(YAWN_MIN), T(YAWN_MAX));
    }
}

void anim_step(void) {
    t += DT;
    spring(&head_y, &head_v, 0, 13, 0.42f);
    if (paw_delay > 0)
        paw_delay -= DT;
    else
        spring(&paw_y, &paw_v, 0, 16, 0.38f);
    spring(&bob, &bob_v, 0, 15, 0.38f);
    for (int i = 0; i < 2; i++) {
        tap_t[i] += DT;
        ear_t[i] += DT;
    }
    wh_t += DT;
    squint_hold -= DT;
    perk_hold -= DT;
    meter_hold -= DT;
    unplug_t += DT;
    power_t += DT;
    shake_t += DT;
    res_t += DT;
    if (theme_step(DT)) {
        shake_t = 0;
        head_v -= 50;
        ear_t[0] = ear_t[1] = 0;
        wh_t = 0;
    }
    flinch_t += DT;
    bolt_t += DT;
    cursor_t += DT;
    keys_t += DT;
    if (cover_t > 0)
        cover_t -= DT;
    if (happy_t > 0)
        happy_t -= DT;
    if (ws_t > 0)
        ws_t -= DT;
    if (tap_cool > 0)
        tap_cool -= DT;
    if (sweat_t >= 0 && (sweat_t += DT) > 1.6f)
        sweat_t = -1;
    age(P.notes);
    age(P.z);

    idle();
    react();
}
