#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-event.h>

#include "../proto.h"

#define BOARD_PATH "/dev/serial/by-id/usb-Raspberry_Pi_Pico_0A6A2EDBDA30B190-if00"

extern sd_event *ev;
extern cat_state_t st;
extern bool verbose;

void st_dirty(bool now);
void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

int board_init(void);
void board_send(uint8_t type, const void *p, size_t n);
void ctl_broadcast(const uint8_t *p, size_t n);
int ctl_init(void);
int client_main(int argc, char **argv);
int usage(void);

int pulse_init(void);
void pulse_capture(bool on);

int bus_init(void);
int hypr_init(void);
int sys_init(void);
int idle_init(void);
int keys_init(void);
