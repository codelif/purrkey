#pragma once

#include <stddef.h>
#include <stdint.h>

#define PROTO_VERSION 5

#define THEME_NAMES "mocha", "latte", "ginger", "midnight", "frappe", "siamese"
#define THEME_COUNT 6
#define PROTO_MAX 96

enum {
    P_HELLO = 0x01,
    P_STATE = 0x10,
    P_TUNE_SET = 0x20,
    P_TUNE_SAVE = 0x21,
    P_TUNE_RESET = 0x22,
    P_TUNE_LIST = 0x23,
    P_PROMPT = 0x30,
    P_PROMPT_CANCEL = 0x31,
    P_LOG = 0x80,
    P_INFO = 0x81,
    P_TUNE_ITEM = 0x82,
    P_PROMPT_DONE = 0x83,
};

enum { PK_PASSKEY = 1, PK_GPG, PK_TOTP, PK_RESET, PK_EXPORT, PK_DELETE, PK_IMPORT };
enum { PR_APPROVE = 1, PR_DECLINE, PR_TIMEOUT, PR_CANCEL, PR_BUSY };

enum {
    H_VOLUME = 1 << 0,
    H_BRIGHT = 1 << 1,
    H_MUSIC = 1 << 2,
    H_KEYS = 1 << 3,
    H_WORKSPACE = 1 << 4,
    H_CURSOR = 1 << 5,
    H_NOTES = 1 << 6,
    H_BATTERY = 1 << 7,
    H_TEMP = 1 << 8,
    H_IDLE = 1 << 9,
    H_MIC = 1 << 10,
    H_CAM = 1 << 11,
    H_POWER = 1 << 12,
    H_FLIP = 1 << 13,
};

typedef struct __attribute__((packed)) {
    uint16_t have;
    uint8_t volume, muted, bright, playing, level;
    uint16_t beats, beat_ms, keys;
    int16_t workspace;
    uint16_t cur_x, cur_y;
    uint16_t notes;
    uint8_t notes_open, battery, charging, temp, idle, suspend, mic, cam;
    uint8_t power, flip;
    int8_t ws_dir;
} cat_state_t;

enum { PW_UNKNOWN, PW_SAVER, PW_BALANCED, PW_PERFORMANCE };

typedef struct __attribute__((packed)) {
    uint8_t version, ntunes;
    uint32_t uptime_ms;
} cat_info_t;

typedef struct __attribute__((packed)) {
    uint8_t id;
    float value, min, max;
    char name[20];
} cat_tune_t;

typedef struct __attribute__((packed)) {
    uint8_t id;
    float value;
} cat_tune_set_t;

typedef struct __attribute__((packed)) {
    uint16_t id;
    uint8_t kind;
    uint16_t timeout_ds;
} cat_prompt_t;

typedef struct __attribute__((packed)) {
    uint16_t id;
    uint8_t result;
} cat_prompt_done_t;

static inline size_t cobs_encode(const uint8_t *in, size_t n, uint8_t *out) {
    size_t o = 1, code_at = 0;
    uint8_t code = 1;
    for (size_t i = 0; i < n; i++) {
        if (in[i]) {
            out[o++] = in[i];
            if (++code == 0xFF) {
                out[code_at] = code;
                code_at = o++;
                code = 1;
            }
        } else {
            out[code_at] = code;
            code_at = o++;
            code = 1;
        }
    }
    out[code_at] = code;
    return o;
}

static inline long cobs_decode(const uint8_t *in, size_t n, uint8_t *out) {
    size_t i = 0, o = 0;
    while (i < n) {
        uint8_t code = in[i++];
        if (!code || i + code - 1 > n)
            return -1;
        for (uint8_t k = 1; k < code; k++)
            out[o++] = in[i++];
        if (code != 0xFF && i < n)
            out[o++] = 0;
    }
    return o;
}
