#include "prompt.h"

#include "cat.h"
#include "link.h"
#include "pico/time.h"
#include "proto.h"
#include "totp.h"

#define HOLD_US 800000
#define DOUBLE_US 300000
#define QMAX 4

typedef struct {
    uint16_t id;
    uint8_t kind;
    float timeout;
    uint32_t hold_us;
    bool hold_ok;
    prompt_cb cb;
    void *u;
} entry_t;

static entry_t q[QMAX];
static int qn;
static uint64_t shown_at, down_at, up_at;
static bool was_down, armed = true, live, held;
static int clicks;
static prompt_view_t view;

const prompt_view_t *prompt_view(void) { return &view; }

static void announce(const entry_t *e, bool on) {
    cat_prompt_evt_t v = {e->id, e->kind, on};
    link_send(P_PROMPT_EVT, &v, sizeof v);
}

static void show(uint64_t now, bool down) {
    live = qn > 0;
    if (!live)
        return;
    shown_at = now;
    armed = !down;
    clicks = 0;
    held = false;
    totp_ui_close(false);
    anim_prompt(q[0].kind);
    announce(&q[0], true);
}

static void finish(int i, uint8_t r, bool down) {
    entry_t e = q[i];
    for (int k = i; k < qn - 1; k++)
        q[k] = q[k + 1];
    qn--;
    if (i == 0) {
        announce(&e, false);
        anim_prompt_done(r);
        live = false;
        armed = !down;
    }
    if (e.cb)
        e.cb(e.id, r, e.u);
}

static bool add(entry_t e) {
    if (qn == QMAX) {
        if (e.cb)
            e.cb(e.id, PR_BUSY, e.u);
        return false;
    }
    q[qn++] = e;
    return true;
}

bool prompt_open(uint16_t id, uint8_t kind, float timeout, prompt_cb cb, void *u) {
    return add((entry_t){id, kind, timeout, HOLD_US, false, cb, u});
}

bool prompt_open_hold(uint16_t id, uint8_t kind, float timeout, uint32_t hold_ms, prompt_cb cb, void *u) {
    return add((entry_t){id, kind, timeout, hold_ms * 1000, true, cb, u});
}

void prompt_cancel(uint16_t id) {
    for (int i = 0; i < qn; i++)
        if (q[i].id == id) {
            finish(i, PR_CANCEL, was_down);
            return;
        }
}

void input_step(bool down) {
    uint64_t now = time_us_64();
    bool press = down && !was_down, release = !down && was_down;
    was_down = down;

    if (!live && qn)
        show(now, down);

    if (live) {
        entry_t *e = &q[0];
        bool indef = e->timeout <= 0, ok = e->hold_ok;
        uint32_t hold_us = e->hold_us;
        float left = indef ? 1 : 1 - (now - shown_at) / (e->timeout * 1e6f);
        if (!armed && !down)
            armed = true;
        else if (armed && press)
            down_at = now;
        else if (armed && down && now - down_at >= hold_us)
            finish(0, ok ? PR_APPROVE : PR_DECLINE, true);
        else if (armed && release)
            finish(0, ok ? PR_DECLINE : PR_APPROVE, false);
        else if (left <= 0)
            finish(0, PR_TIMEOUT, down);
        if (live) {
            view.kind = q[0].kind;
            view.indef = indef;
            view.hold_ok = ok;
            view.left = left;
            view.hold = armed && down ? (now - down_at) / (float)hold_us : 0;
        } else {
            view.kind = 0;
            view.hold = 0;
        }
        view.press = down;
        return;
    }

    view.kind = 0;
    view.hold = 0;
    view.press = down;
    if (!armed) {
        if (!down)
            armed = true;
        return;
    }
    if (press) {
        down_at = now;
        totp_ui_touch();
    }
    if (down && !held && totp_ui_active() && now - down_at >= HOLD_US) {
        held = true;
        clicks = 0;
        totp_ui_pick();
    }
    if (release) {
        if (held) {
            held = false;
            return;
        }
        up_at = now;
        if (++clicks == 2) {
            clicks = 0;
            if (totp_ui_active())
                totp_ui_close(true);
            else
                totp_ui_open(-1);
        }
    }
    if (clicks == 1 && !down && now - up_at >= DOUBLE_US) {
        clicks = 0;
        if (totp_ui_active())
            totp_ui_step();
        else
            anim_pet();
    }
}
