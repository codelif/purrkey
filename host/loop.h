#pragma once

#include <stdbool.h>
#include <stdint.h>

// times are absolute CLOCK_MONOTONIC microseconds, same clock sd_bus_get_timeout uses
#define L_NEVER UINT64_MAX

enum { L_IN = 1, L_OUT = 2, L_HUP = 4, L_ERR = 8 };

typedef struct lsrc lsrc_t;
typedef void (*l_io_fn)(lsrc_t *s, int fd, int events, void *u);
typedef void (*l_fn)(lsrc_t *s, void *u);

int loop_init(void);
int loop_run(void);
void loop_exit(int code);
uint64_t loop_now(void);

lsrc_t *loop_io(int fd, int events, l_io_fn cb, void *u);
void loop_io_set(lsrc_t *s, int events);

// one-shot: disarmed before the callback runs, re-arm from inside it to repeat
lsrc_t *loop_timer(uint64_t at, l_fn cb, void *u);
void loop_timer_set(lsrc_t *s, uint64_t at);
uint64_t loop_timer_get(const lsrc_t *s);
void loop_once(uint64_t delay, l_fn cb, void *u);

// runs every iteration while on, and the loop doesn't block meanwhile
lsrc_t *loop_defer(l_fn cb, void *u);
void loop_defer_set(lsrc_t *s, bool on);

// runs right before the loop goes to sleep
lsrc_t *loop_prepare(l_fn cb, void *u);

lsrc_t *loop_signal(int sig, l_fn cb, void *u);

// safe from inside any callback, memory goes away at the end of the iteration
void loop_free(lsrc_t *s);
