#pragma once

#include "loop.h"

enum { LK_IO, LK_TIMER, LK_DEFER, LK_PREP, LK_SIG };

struct lsrc {
    lsrc_t *next;
    int kind, fd, events, sig;
    bool dead, on, once;
    uint64_t at;
    l_io_fn io;
    l_fn fn;
    void *u, *os;
};

// shared bookkeeping in loop.c, driven by the per-os backend
extern int loop_code;
extern bool loop_stop;
uint64_t loop_deadline(void);
void loop_fire_io(lsrc_t *s, int events);
void loop_fire_sig(int sig);
void loop_fire_prepare(void);
void loop_tick(void);

// per-os backend
int os_init(void);
int os_run(void);
void os_stop(void);
int os_io_add(lsrc_t *s);
void os_io_mod(lsrc_t *s);
void os_io_del(lsrc_t *s);
int os_sig_add(lsrc_t *s);
void os_sig_del(lsrc_t *s);
