#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef void (*prompt_cb)(uint16_t id, uint8_t result, void *u);

typedef struct {
    uint8_t kind;
    bool indef, hold_ok;
    float left, hold, press;
} prompt_view_t;

bool prompt_open(uint16_t id, uint8_t kind, float timeout, prompt_cb cb, void *u);
bool prompt_open_hold(uint16_t id, uint8_t kind, float timeout, uint32_t hold_ms, prompt_cb cb, void *u);
void prompt_cancel(uint16_t id);
void input_step(bool down);
const prompt_view_t *prompt_view(void);
