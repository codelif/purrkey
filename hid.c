#include "hid.h"

#include <string.h>

#include "hardware/irq.h"
#include "pico/critical_section.h"
#include "pico/multicore.h"
#include "pico/platform.h"
#include "pico/rand.h"
#include "pico/time.h"
#include "hardware/timer.h"
#include "tusb.h"

#define BROADCAST 0xffffffffu
#define TXQ 48

enum { E_INVALID_CMD = 1, E_INVALID_LEN = 3, E_INVALID_SEQ = 4, E_MSG_TIMEOUT = 5, E_BUSY = 6, E_INVALID_CHANNEL = 0x0b };
enum { IDLE, RX, READY, BUSY };

static uint8_t buf[HID_MAX_MSG];
static hid_msg_t msg = {.data = buf};
static volatile int state;
static volatile bool cancel;
static uint16_t got;
static uint8_t seq, ka;
static uint64_t last_us, ka_us;

static uint8_t txq[TXQ][HID_PACKET];
static volatile int tx_head, tx_tail;
static volatile bool tx_busy;
static critical_section_t cs;
static int bell = -1;

static void kick(void) {
    if (get_core_num() != 0) {
        multicore_doorbell_set_other_core(bell);
        return;
    }
    if (tx_busy || tx_head == tx_tail || !tud_hid_ready())
        return;
    tx_busy = tud_hid_report(0, txq[tx_tail], HID_PACKET);
}

void tud_hid_report_complete_cb(uint8_t instance, const uint8_t *report, uint16_t len) {
    (void)instance, (void)report, (void)len;
    critical_section_enter_blocking(&cs);
    tx_busy = false;
    tx_tail = (tx_tail + 1) % TXQ;
    kick();
    critical_section_exit(&cs);
}

static void on_bell(void) {
    if (!multicore_doorbell_is_set_current_core(bell))
        return;
    multicore_doorbell_clear_current_core(bell);
    critical_section_enter_blocking(&cs);
    kick();
    critical_section_exit(&cs);
}

void hid_init(void) {
    critical_section_init(&cs);
    bell = multicore_doorbell_claim_unused(1u << 0, true);
    uint n = multicore_doorbell_irq_num(bell);
    irq_add_shared_handler(n, on_bell, PICO_SHARED_IRQ_HANDLER_DEFAULT_ORDER_PRIORITY);
    irq_set_enabled(n, true);
}

static void send(uint32_t cid, uint8_t cmd, const uint8_t *d, size_t n) {
    size_t off = 0;
    for (int s = -1; off < n || s < 0; s++) {
        int next = (tx_head + 1) % TXQ;
        while (next == tx_tail && get_core_num() != 0) {
            kick();
            critical_section_exit(&cs);
            busy_wait_us(200);
            critical_section_enter_blocking(&cs);
        }
        if (next == tx_tail)
            break;
        uint8_t *p = txq[tx_head];
        memset(p, 0, HID_PACKET);
        memcpy(p, &cid, 4);
        size_t room;
        if (s < 0) {
            p[4] = cmd;
            p[5] = n >> 8;
            p[6] = n;
            room = HID_PACKET - 7;
        } else {
            p[4] = s;
            room = HID_PACKET - 5;
        }
        size_t k = n - off < room ? n - off : room;
        memcpy(p + HID_PACKET - room, d + off, k);
        off += k;
        tx_head = next;
    }
    kick();
}

static void err_to(uint32_t cid, uint8_t code) { send(cid, HID_ERROR, &code, 1); }

static void on_init(uint32_t cid, const uint8_t *p) {
    if ((p[5] << 8 | p[6]) != 8) {
        err_to(cid, E_INVALID_LEN);
        return;
    }
    if (cid != BROADCAST && cid == msg.cid && state != BUSY)
        state = IDLE;
    uint8_t r[17];
    memcpy(r, p + 7, 8);
    uint32_t n = cid;
    while (cid == BROADCAST && (n == 0 || n == BROADCAST))
        n = get_rand_32();
    memcpy(r + 8, &n, 4);
    r[12] = 2, r[13] = 1, r[14] = 0, r[15] = 0, r[16] = 0x01 | 0x04;
    send(cid, HID_INIT, r, sizeof r);
}

static void rx(const uint8_t *p);

void tud_hid_set_report_cb(uint8_t instance, uint8_t id, hid_report_type_t type, const uint8_t *p, uint16_t n) {
    (void)instance, (void)id, (void)type;
    if (n < HID_PACKET)
        return;
    critical_section_enter_blocking(&cs);
    rx(p);
    critical_section_exit(&cs);
}

static void rx(const uint8_t *p) {
    uint32_t cid;
    memcpy(&cid, p, 4);
    if (p[4] & 0x80) {
        uint8_t cmd = p[4];
        if (cmd == HID_INIT) {
            on_init(cid, p);
            return;
        }
        if (cmd == HID_CANCEL) {
            if ((state == READY || state == BUSY) && cid == msg.cid)
                cancel = true;
            return;
        }
        if (cid == 0 || cid == BROADCAST) {
            err_to(cid, E_INVALID_CHANNEL);
            return;
        }
        if (state != IDLE && !(state == RX && cid == msg.cid)) {
            err_to(cid, E_BUSY);
            return;
        }
        if (state == RX) {
            state = IDLE;
            err_to(cid, E_INVALID_SEQ);
            return;
        }
        uint16_t len = p[5] << 8 | p[6];
        if (len > HID_MAX_MSG) {
            err_to(cid, E_INVALID_LEN);
            return;
        }
        msg.cid = cid, msg.cmd = cmd, msg.len = len;
        got = len < HID_PACKET - 7 ? len : HID_PACKET - 7;
        memcpy(buf, p + 7, got);
        seq = 0;
        last_us = time_us_64();
        cancel = false;
        state = got == len ? READY : RX;
        return;
    }
    if (state != RX || cid != msg.cid)
        return;
    if (p[4] != seq++) {
        state = IDLE;
        err_to(cid, E_INVALID_SEQ);
        return;
    }
    uint16_t k = msg.len - got < HID_PACKET - 5 ? msg.len - got : HID_PACKET - 5;
    memcpy(buf + got, p + 5, k);
    got += k;
    last_us = time_us_64();
    if (got == msg.len)
        state = READY;
}

uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t id, hid_report_type_t type, uint8_t *b, uint16_t n) {
    (void)instance, (void)id, (void)type, (void)b, (void)n;
    return 0;
}

const hid_msg_t *hid_poll(void) {
    critical_section_enter_blocking(&cs);
    uint64_t now = time_us_64();
    if (state == RX && now - last_us > 500000) {
        state = IDLE;
        err_to(msg.cid, E_MSG_TIMEOUT);
    }
    bool take = state == READY;
    if (take)
        state = BUSY;
    if (state == BUSY && ka && now - ka_us > 100000) {
        ka_us = now;
        send(msg.cid, HID_KEEPALIVE, &ka, 1);
    }
    critical_section_exit(&cs);
    if (!take)
        return NULL;
    ka = 0;
    switch (msg.cmd) {
    case HID_PING:
        hid_reply(HID_PING, buf, msg.len);
        return NULL;
    case HID_WINK:
    case HID_MSG:
    case HID_CBOR:
        return &msg;
    }
    hid_error(E_INVALID_CMD);
    return NULL;
}

void hid_reply(uint8_t cmd, const void *data, size_t len) {
    critical_section_enter_blocking(&cs);
    ka = 0;
    send(msg.cid, cmd, data, len);
    state = IDLE;
    critical_section_exit(&cs);
}

void hid_error(uint8_t code) { hid_reply(HID_ERROR, &code, 1); }

void hid_status(uint8_t s) {
    critical_section_enter_blocking(&cs);
    if (s && !ka)
        ka_us = 0;
    ka = s;
    critical_section_exit(&cs);
}

bool hid_cancelled(void) { return cancel; }
