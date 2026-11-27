#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "proto.h"

void totp_init(void);
bool totp_get(int i, totp_rec_t *out);
int totp_count(void);
uint32_t totp_tag(const totp_rec_t *r);
int totp_add(const totp_rec_t *r);
bool totp_del(int i);
bool totp_commit(void);
void totp_rollback(void);

void totp_time_set(int64_t unix_ms);
bool totp_time(int64_t *unix_ms);
uint32_t totp_code(const totp_rec_t *r, int64_t unix_ms, int *left_s);

void totp_ui_banner(int idx);
int totp_ui_banner_idx(void);
void totp_ui_open(int sel);
void totp_ui_close(bool wiggle);
bool totp_ui_active(void);
void totp_ui_touch(void);
void totp_ui_step(void);
void totp_ui_pick(void);
void totp_ui_poll(void);
void totp_ui_draw(uint16_t *f);
