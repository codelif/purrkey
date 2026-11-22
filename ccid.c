#include "ccid.h"

#include <string.h>

#include "device/usbd_pvt.h"
#include "hardware/irq.h"
#include "hardware/sync.h"
#include "pico/multicore.h"
#include "pico/usb_reset_tusb.h"
#include "pico/time.h"
#include "tusb.h"

#define PKT 64

static uint8_t ep_in, ep_out;
static uint8_t rx_pkt[PKT] __attribute__((aligned(4)));
static uint8_t rx[CCID_MAX];
static size_t rx_got;
static volatile size_t rx_len;
static volatile bool rx_ready;

static uint8_t tx[CCID_MAX] __attribute__((aligned(4)));
static volatile size_t tx_len;
static volatile bool tx_pending, tx_final, tx_busy;
static bool cur_final, zlp;
static int bell = -1;

static void arm_rx(void) {
    if (ep_out && !usbd_edpt_xfer(0, ep_out, rx_pkt, PKT))
        rx_got = 0;
}

static void kick(void) {
    if (tx_busy || !tx_pending)
        return;
    tx_busy = true;
    cur_final = tx_final;
    tx_pending = false;
    zlp = false;
    if (!ep_in || !usbd_edpt_xfer(0, ep_in, tx, tx_len)) {
        tx_busy = false;
        if (cur_final)
            arm_rx();
    }
}

static void on_bell(void) {
    if (!multicore_doorbell_is_set_current_core(bell))
        return;
    multicore_doorbell_clear_current_core(bell);
    kick();
}

void ccid_init(void) {
    bell = multicore_doorbell_claim_unused(1u << 0, true);
    uint n = multicore_doorbell_irq_num(bell);
    irq_add_shared_handler(n, on_bell, PICO_SHARED_IRQ_HANDLER_DEFAULT_ORDER_PRIORITY);
    irq_set_enabled(n, true);
}

const uint8_t *ccid_poll(size_t *n) {
    if (!rx_ready)
        return NULL;
    __dmb();
    *n = rx_len;
    return rx;
}

void ccid_send(const uint8_t *msg, size_t n, bool final) {
    while (tx_pending || tx_busy)
        busy_wait_us(100);
    memcpy(tx, msg, n);
    tx_len = n;
    tx_final = final;
    if (final)
        rx_ready = false;
    __dmb();
    tx_pending = true;
    multicore_doorbell_set_other_core(bell);
}

static void d_init(void) {}

static bool d_deinit(void) { return true; }

static void d_reset(uint8_t rhport) {
    (void)rhport;
    ep_in = ep_out = 0;
    rx_got = 0;
    tx_busy = false;
}

static uint16_t d_open(uint8_t rhport, const tusb_desc_interface_t *itf, uint16_t max_len) {
    if (itf->bInterfaceClass != 0x0b)
        return 0;
    const uint8_t *p = (const uint8_t *)itf;
    uint16_t len = tu_desc_len(p);
    p = tu_desc_next(p);
    int eps = 0;
    while (len < max_len && eps < itf->bNumEndpoints) {
        if (tu_desc_type(p) == TUSB_DESC_ENDPOINT) {
            const tusb_desc_endpoint_t *e = (const tusb_desc_endpoint_t *)p;
            if (!usbd_edpt_open(rhport, e))
                return 0;
            if (tu_edpt_dir(e->bEndpointAddress) == TUSB_DIR_IN)
                ep_in = e->bEndpointAddress;
            else
                ep_out = e->bEndpointAddress;
            eps++;
        }
        len += tu_desc_len(p);
        p = tu_desc_next(p);
    }
    rx_got = 0;
    if (!rx_ready)
        arm_rx();
    return len;
}

static bool d_control(uint8_t rhport, uint8_t stage, const tusb_control_request_t *req) {
    if (stage != CONTROL_STAGE_SETUP)
        return true;
    if (req->bmRequestType_bit.type == TUSB_REQ_TYPE_CLASS && req->bRequest == 1)
        return tud_control_status(rhport, req);
    return false;
}

static bool d_xfer(uint8_t rhport, uint8_t ep, xfer_result_t res, uint32_t n) {
    (void)rhport, (void)res;
    if (ep == ep_out) {
        if (rx_got + n > CCID_MAX)
            rx_got = 0;
        else {
            memcpy(rx + rx_got, rx_pkt, n);
            rx_got += n;
        }
        if (rx_got >= CCID_HDR) {
            size_t want = CCID_HDR + (rx[1] | rx[2] << 8 | (uint32_t)rx[3] << 16 | (uint32_t)rx[4] << 24);
            if (want > CCID_MAX)
                rx_got = 0;
            else if (rx_got >= want) {
                rx_len = want;
                rx_got = 0;
                __dmb();
                rx_ready = true;
                return true;
            } else if (n < PKT)
                rx_got = 0;
        } else if (n < PKT)
            rx_got = 0;
        arm_rx();
        return true;
    }
    if (ep == ep_in) {
        if (!zlp && n && n % PKT == 0 && usbd_edpt_xfer(0, ep_in, NULL, 0)) {
            zlp = true;
            return true;
        }
        tx_busy = false;
        if (cur_final)
            arm_rx();
        kick();
    }
    return true;
}

static const usbd_class_driver_t drivers[2] = {{
    .name = "ccid",
    .init = d_init,
    .deinit = d_deinit,
    .reset = d_reset,
    .open = d_open,
    .control_xfer_cb = d_control,
    .xfer_cb = d_xfer,
}, {
    .name = "reset",
    .init = usb_reset_interface_init,
    .reset = usb_reset_interface_reset,
    .open = usb_reset_interface_open,
    .control_xfer_cb = usb_reset_interface_control_xfer_cb,
    .xfer_cb = usb_reset_interface_xfer_cb,
}};

const usbd_class_driver_t *usbd_app_driver_get_cb(uint8_t *count) {
    *count = 2;
    return drivers;
}

