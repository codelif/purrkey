#include "pico/unique_id.h"
#include "pico/usb_reset.h"
#include "tusb.h"
#include "ccid.h"
#include "hid.h"

enum { ITF_CDC, ITF_CDC_DATA, ITF_HID, ITF_CCID, ITF_RESET, ITF_MAX };
enum { STR_LANG, STR_MANUF, STR_PRODUCT, STR_SERIAL, STR_CDC, STR_HID, STR_CCID, STR_RESET };

#define EP_CDC_NOTIF 0x81
#define EP_CDC_OUT 0x02
#define EP_CDC_IN 0x82
#define EP_HID_OUT 0x03
#define EP_HID_IN 0x83
#define EP_CCID_OUT 0x04
#define EP_CCID_IN 0x84

static const uint8_t report_desc[] = {TUD_HID_REPORT_DESC_FIDO_U2F(HID_PACKET)};

#define CFG_LEN (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN + TUD_HID_INOUT_DESC_LEN + CCID_DESC_LEN + TUD_RPI_RESET_DESC_LEN)

static const tusb_desc_device_t dev = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = USBD_VID,
    .idProduct = USBD_PID,
    .bcdDevice = 0x0100,
    .iManufacturer = STR_MANUF,
    .iProduct = STR_PRODUCT,
    .iSerialNumber = STR_SERIAL,
    .bNumConfigurations = 1,
};

static const uint8_t cfg[CFG_LEN] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_MAX, 0, CFG_LEN, 0, 250),
    TUD_CDC_DESCRIPTOR(ITF_CDC, STR_CDC, EP_CDC_NOTIF, 8, EP_CDC_OUT, EP_CDC_IN, 64),
    TUD_HID_INOUT_DESCRIPTOR(ITF_HID, STR_HID, HID_ITF_PROTOCOL_NONE, sizeof report_desc, EP_HID_OUT, EP_HID_IN, HID_PACKET, 5),
    TUD_CCID_DESCRIPTOR(ITF_CCID, STR_CCID, EP_CCID_OUT, EP_CCID_IN),
    TUD_RPI_RESET_DESCRIPTOR(ITF_RESET, STR_RESET),
};

static char serial[PICO_UNIQUE_BOARD_ID_SIZE_BYTES * 2 + 1];
static const char *const strs[] = {
    [STR_MANUF] = USBD_MANUFACTURER,
    [STR_PRODUCT] = USBD_PRODUCT,
    [STR_SERIAL] = serial,
    [STR_CDC] = "purrkey link",
    [STR_HID] = "purrkey fido",
    [STR_CCID] = "purrkey card",
    [STR_RESET] = "Reset",
};

const uint8_t *tud_descriptor_device_cb(void) { return (const uint8_t *)&dev; }

const uint8_t *tud_descriptor_configuration_cb(uint8_t index) {
    (void)index;
    return cfg;
}

const uint8_t *tud_hid_descriptor_report_cb(uint8_t instance) {
    (void)instance;
    return report_desc;
}

const uint16_t *tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
    (void)langid;
    static uint16_t out[32];
    if (!serial[0])
        pico_get_unique_board_id_string(serial, sizeof serial);
    int n = 0;
    if (index == STR_LANG) {
        out[1] = 0x0409;
        n = 1;
    } else {
        if (index >= sizeof strs / sizeof *strs || !strs[index])
            return NULL;
        for (const char *s = strs[index]; *s && n < 31; s++)
            out[1 + n++] = *s;
    }
    out[0] = (TUSB_DESC_STRING << 8) | (2 * n + 2);
    return out;
}
