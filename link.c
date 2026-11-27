#include "link.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "mgmt.h"
#include "osu.h"
#include "pico/stdio/driver.h"
#include "pico/stdio_usb.h"
#include "pico/stdlib.h"
#include "prompt.h"
#include "totp.h"
#include "tune.h"

cat_state_t link_state;
static uint32_t last_ms;
static uint8_t rx[2 * PROTO_MAX];
static size_t rx_n;
static bool rx_drop;

void link_send(uint8_t type, const void *p, size_t n) {
    uint8_t raw[PROTO_MAX + 1], enc[PROTO_MAX + 4];
    if (n > PROTO_MAX)
        n = PROTO_MAX;
    raw[0] = type;
    memcpy(raw + 1, p, n);
    size_t m = cobs_encode(raw, n + 1, enc);
    enc[m++] = 0;
    stdio_usb.out_chars((const char *)enc, m);
}

void link_log(const char *fmt, ...) {
    char s[PROTO_MAX];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    link_send(P_LOG, s, n < 0 ? 0 : n >= (int)sizeof s ? sizeof s - 1 : (size_t)n);
}

static void send_tune(int i) {
    cat_tune_t t = {i, tune[i], tune_min(i), tune_max(i), {0}};
    strncpy(t.name, tune_name(i), sizeof t.name - 1);
    link_send(P_TUNE_ITEM, &t, sizeof t);
}

static void send_all(void) {
    cat_info_t info = {PROTO_VERSION, T_COUNT, to_ms_since_boot(get_absolute_time())};
    link_send(P_INFO, &info, sizeof info);
    for (int i = 0; i < T_COUNT; i++)
        send_tune(i);
}

static void host_done(uint16_t id, uint8_t r, void *u) {
    cat_prompt_done_t d = {id, r};
    link_send(P_PROMPT_DONE, &d, sizeof d);
}

static void dispatch(const uint8_t *p, size_t n) {
    if (!n)
        return;
    const uint8_t *d = p + 1;
    n--;
    switch (p[0]) {
    case P_HELLO:
    case P_TUNE_LIST:
        send_all();
        break;
    case P_STATE:
        if (n == sizeof link_state) {
            memcpy(&link_state, d, n);
            last_ms = to_ms_since_boot(get_absolute_time());
        }
        break;
    case P_TUNE_SET:
        if (n == sizeof(cat_tune_set_t)) {
            cat_tune_set_t s;
            memcpy(&s, d, n);
            if (tune_set(s.id, s.value))
                send_tune(s.id);
        }
        break;
    case P_TUNE_SAVE:
        link_log(tune_save() ? "tunables saved" : "tunable save failed");
        break;
    case P_PROMPT:
        if (n == sizeof(cat_prompt_t)) {
            cat_prompt_t q;
            memcpy(&q, d, n);
            prompt_open(q.id, q.kind, q.timeout_ds / 10.f, host_done, NULL);
        }
        break;
    case P_PROMPT_CANCEL:
        if (n == sizeof(uint16_t)) {
            uint16_t id;
            memcpy(&id, d, n);
            prompt_cancel(id);
        }
        break;
    case P_TIME:
        if (n == sizeof(cat_time_t)) {
            cat_time_t t;
            memcpy(&t, d, n);
            totp_time_set(t.unix_ms);
        }
        break;
    case P_TUNE_RESET:
        tune_reset();
        send_all();
        break;
    default:
        if (p[0] >= P_OSU_MAP && p[0] <= P_OSU_EVT)
            osu_packet(p[0], d, n);
        else if (p[0] >= P_MG_FIRST && p[0] <= P_MG_LAST)
            mgmt_submit(p, n + 1);
    }
}

void link_poll(void) {
    char buf[64];
    int n;
    while ((n = stdio_usb.in_chars(buf, sizeof buf)) > 0) {
        for (int i = 0; i < n; i++) {
            uint8_t b = buf[i];
            if (b) {
                if (rx_n < sizeof rx)
                    rx[rx_n++] = b;
                else
                    rx_drop = true;
                continue;
            }
            uint8_t out[sizeof rx];
            long m = rx_drop ? -1 : cobs_decode(rx, rx_n, out);
            if (m > 0)
                dispatch(out, m);
            rx_n = 0;
            rx_drop = false;
        }
    }
    if (!link_host())
        link_state.have = link_state.suspend && (link_state.have & H_IDLE) ? H_IDLE : 0;
}

bool link_host(void) {
    return last_ms && to_ms_since_boot(get_absolute_time()) - last_ms < T(HOST_TIMEOUT) * 1000;
}
