#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HID_PACKET 64
#define HID_MAX_MSG 2048

enum {
    HID_PING = 0x81,
    HID_MSG = 0x83,
    HID_INIT = 0x86,
    HID_WINK = 0x88,
    HID_CBOR = 0x90,
    HID_CANCEL = 0x91,
    HID_KEEPALIVE = 0xbb,
    HID_ERROR = 0xbf,
};

enum { KA_PROCESSING = 1, KA_UPNEEDED = 2 };

typedef struct {
    uint32_t cid;
    uint8_t cmd;
    uint16_t len;
    uint8_t *data;
} hid_msg_t;

void hid_init(void);
const hid_msg_t *hid_poll(void);
void hid_reply(uint8_t cmd, const void *data, size_t len);
void hid_error(uint8_t code);
void hid_status(uint8_t ka);
bool hid_cancelled(void);
