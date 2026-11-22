#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CCID_HDR 10
#define CCID_MAX 512
#define CCID_DESC_LEN (9 + 54 + 7 + 7)

#define TUD_CCID_DESCRIPTOR(itf, str, ep_out, ep_in)                                                                   \
    9, TUSB_DESC_INTERFACE, itf, 0, 2, 0x0b, 0, 0, str,                                                                \
    54, 0x21, 0x10, 0x01, 0, 0x07, 0x02, 0, 0, 0, 0xa0, 0x0f, 0, 0, 0xa0, 0x0f, 0, 0, 0, 0x80, 0x25, 0, 0, 0x80, 0x25, \
    0, 0, 0, 0xfe, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x7a, 0x04, 0x02, 0, 0x0f, 0x01, 0, 0, 0xff, 0xff, 0, 0, 0, 1,     \
    7, TUSB_DESC_ENDPOINT, ep_out, TUSB_XFER_BULK, 64, 0, 0,                                                           \
    7, TUSB_DESC_ENDPOINT, ep_in, TUSB_XFER_BULK, 64, 0, 0

void ccid_init(void);
const uint8_t *ccid_poll(size_t *n);
void ccid_send(const uint8_t *msg, size_t n, bool final);
