#pragma once

#include <stddef.h>
#include <stdint.h>

#define PROTO_VERSION 8

#define THEME_NAMES \
    "mocha", "latte", "ginger", "midnight", "frappe", "siamese", "classic-dark", "classic-light", \
    "gruvbox-dark", "gruvbox-light", "rosepine-dark", "rosepine-light", "tokyonight-dark", \
    "tokyonight-light", "kanagawa-dark", "kanagawa-light", "solarized-dark", "solarized-light", \
    "nord-dark", "nord-light", "dracula", "everforest-dark", "everforest-light", "onedark", \
    "github-dark", "github-light"
#define THEME_COUNT 26
#define PROTO_MAX 224

enum {
    P_HELLO = 0x01,
    P_STATE = 0x10,
    P_TUNE_SET = 0x20,
    P_TUNE_SAVE = 0x21,
    P_TUNE_RESET = 0x22,
    P_TUNE_LIST = 0x23,
    P_TIME = 0x24,
    P_PROMPT = 0x30,
    P_PROMPT_CANCEL = 0x31,
    P_PK_LIST = 0x40,
    P_PK_DELETE = 0x41,
    P_BK_BEGIN = 0x42,
    P_BK_READ = 0x43,
    P_RS_BEGIN = 0x44,
    P_RS_WRITE = 0x45,
    P_RS_END = 0x46,
    P_BK_END = 0x47,
    P_MG_CANCEL = 0x48,
    P_TO_LIST = 0x49,
    P_TO_CODE = 0x4a,
    P_TO_DELETE = 0x4b,
    P_TO_BEGIN = 0x4c,
    P_TO_WRITE = 0x4d,
    P_TO_END = 0x4e,
    P_OSU_MAP = 0x50,
    P_OSU_OBJ = 0x51,
    P_OSU_PATH = 0x52,
    P_OSU_CLOCK = 0x53,
    P_OSU_CUR = 0x54,
    P_OSU_EVT = 0x55,
    P_LOG = 0x80,
    P_INFO = 0x81,
    P_TUNE_ITEM = 0x82,
    P_PROMPT_DONE = 0x83,
    P_PK_ITEM = 0x84,
    P_PK_END = 0x85,
    P_MG_RESULT = 0x86,
    P_BK_KEY = 0x87,
    P_BK_DATA = 0x88,
    P_TO_ITEM = 0x89,
    P_TO_LAST = 0x8a,
    P_TO_VALUE = 0x8b,
    P_TO_DONE = 0x8c,
    P_PROMPT_EVT = 0x90,
    P_TO_PUSH = 0x91,
};

#define P_MG_FIRST P_PK_LIST
#define P_MG_LAST P_TO_END
#define P_MG_REPLY(t) ((t) >= P_PK_ITEM && (t) <= P_TO_DONE)
#define BK_CHUNK 128
#define BK_CHUNKS_PER_SEC 32

enum { MG_OK, MG_DENIED, MG_BADARG, MG_NOSESSION, MG_MAC, MG_TOOLATE, MG_BUSY, MG_FLASH, MG_GONE, MG_NOTIME };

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

typedef struct __attribute__((packed)) {
    uint16_t idx;
    uint32_t seq;
    uint8_t id8[8];
    uint8_t rp_len, name_len, disp_len;
    char text[192];
} cat_pk_item_t;

typedef struct __attribute__((packed)) {
    uint16_t idx;
    uint8_t id8[8];
} cat_pk_delete_t;

typedef struct __attribute__((packed)) {
    uint8_t status, prompt;
} cat_mg_result_t;

typedef struct __attribute__((packed)) {
    uint8_t pub[64];
    uint64_t sectors;
} cat_bk_key_t;

#define TOTP_SLOTS 64
#define TOTP_SECRET 48
#define TOTP_ISSUER 28
#define TOTP_NAME 44

enum { TA_SHA1 = 1, TA_SHA256, TA_SHA512 };

typedef struct __attribute__((packed)) {
    uint8_t used, algo, digits, period, secret_len, issuer_len, name_len, pad;
    uint8_t secret[TOTP_SECRET];
    char issuer[TOTP_ISSUER];
    char name[TOTP_NAME];
} totp_rec_t;

typedef struct __attribute__((packed)) {
    int64_t unix_ms;
} cat_time_t;

typedef struct __attribute__((packed)) {
    uint8_t idx, algo, digits, period;
    uint32_t tag;
    uint8_t issuer_len, name_len;
    char text[TOTP_ISSUER + TOTP_NAME];
} cat_to_item_t;

typedef struct __attribute__((packed)) {
    uint8_t idx;
    uint32_t tag;
} cat_to_ref_t;

typedef struct __attribute__((packed)) {
    uint32_t code;
    uint8_t digits, left_s;
} cat_to_value_t;

typedef struct __attribute__((packed)) {
    uint8_t added, skipped, full;
} cat_to_done_t;

typedef struct __attribute__((packed)) {
    uint16_t id;
    uint8_t kind, open;
} cat_prompt_evt_t;

typedef struct __attribute__((packed)) {
    uint16_t chunk;
    uint8_t ct[BK_CHUNK], mac[16];
} cat_bk_data_t;

// osu coordinates go over the wire as osu px * 8, playfield is 512x384
#define OSU_FX 8
#define OSU_OBJS 9
#define OSU_PTS 50

enum { OS_OFF, OS_MENU, OS_SELECT, OS_PLAY, OS_RESULT };
enum { OK_CIRCLE = 1, OK_SLIDER, OK_SPINNER };
enum { OF_PAUSED = 1, OF_KIAI = 2, OF_BREAK = 4, OF_STD = 8 };
enum { OC_NEAR = 1, OC_FOCUS = 2 };
enum { OE_300 = 1, OE_100, OE_50, OE_MISS, OE_BREAK, OE_FAIL, OE_PASS, OE_RETRY };

typedef struct __attribute__((packed)) {
    uint16_t gen;
    uint8_t scene, pal_n;
    uint8_t pal[8][3];
    uint16_t radius, preempt, fadein, w300, w100, w50;
} cat_osu_map_t;

typedef struct __attribute__((packed)) {
    uint16_t idx;
    uint8_t kind, col, spans;
    int32_t t, end;
    int16_t x, y, ex, ey;
    uint16_t npts;
} cat_osu_obj_t;

typedef struct __attribute__((packed)) {
    uint16_t gen;
    uint8_t n;
    cat_osu_obj_t o[OSU_OBJS];
} cat_osu_objs_t;

typedef struct __attribute__((packed)) {
    uint16_t gen, idx, off;
    uint8_t n;
    int16_t p[OSU_PTS][2];
} cat_osu_path_t;

typedef struct __attribute__((packed)) {
    uint16_t gen;
    uint8_t scene, flags;
    int32_t ms, beat_t0;
    float rate, beat_ms;
    uint16_t combo;
} cat_osu_clock_t;

typedef struct __attribute__((packed)) {
    int16_t x, y;
    uint16_t u, v;
    uint8_t flags;
} cat_osu_cur_t;

typedef struct __attribute__((packed)) {
    uint16_t gen;
    uint8_t type;
    uint16_t idx, val;
} cat_osu_evt_t;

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
