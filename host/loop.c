#include "loop_int.h"

#include <stdlib.h>
#include <time.h>

static lsrc_t *all;
static bool reap;
int loop_code;
bool loop_stop;

uint64_t loop_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static lsrc_t *mk(int kind, l_fn fn, void *u) {
    lsrc_t *s = calloc(1, sizeof *s);
    if (!s)
        return NULL;
    s->kind = kind, s->fn = fn, s->u = u, s->fd = -1, s->at = L_NEVER;
    s->next = all;
    all = s;
    return s;
}

int loop_init(void) { return os_init(); }

int loop_run(void) {
    loop_stop = false;
    return os_run();
}

void loop_exit(int code) {
    loop_code = code;
    loop_stop = true;
    os_stop();
}

lsrc_t *loop_io(int fd, int events, l_io_fn cb, void *u) {
    lsrc_t *s = mk(LK_IO, NULL, u);
    if (!s)
        return NULL;
    s->fd = fd, s->events = events, s->io = cb;
    if (os_io_add(s) < 0) {
        s->dead = reap = true;
        return NULL;
    }
    return s;
}

void loop_io_set(lsrc_t *s, int events) {
    if (s && !s->dead && s->events != events) {
        s->events = events;
        os_io_mod(s);
    }
}

lsrc_t *loop_timer(uint64_t at, l_fn cb, void *u) {
    lsrc_t *s = mk(LK_TIMER, cb, u);
    if (s)
        s->at = at;
    return s;
}

void loop_timer_set(lsrc_t *s, uint64_t at) {
    if (s && !s->dead)
        s->at = at;
}

uint64_t loop_timer_get(const lsrc_t *s) { return s && !s->dead ? s->at : L_NEVER; }

void loop_once(uint64_t delay, l_fn cb, void *u) {
    lsrc_t *s = loop_timer(loop_now() + delay, cb, u);
    if (s)
        s->once = true;
}

lsrc_t *loop_defer(l_fn cb, void *u) {
    lsrc_t *s = mk(LK_DEFER, cb, u);
    if (s)
        s->on = true;
    return s;
}

void loop_defer_set(lsrc_t *s, bool on) {
    if (s && !s->dead)
        s->on = on;
}

lsrc_t *loop_prepare(l_fn cb, void *u) { return mk(LK_PREP, cb, u); }

lsrc_t *loop_signal(int sig, l_fn cb, void *u) {
    lsrc_t *s = mk(LK_SIG, cb, u);
    if (!s)
        return NULL;
    s->sig = sig;
    if (os_sig_add(s) < 0) {
        s->dead = reap = true;
        return NULL;
    }
    return s;
}

void loop_free(lsrc_t *s) {
    if (!s || s->dead)
        return;
    s->dead = reap = true;
    if (s->kind == LK_IO)
        os_io_del(s);
    else if (s->kind == LK_SIG)
        os_sig_del(s);
}

uint64_t loop_deadline(void) {
    uint64_t d = L_NEVER;
    for (lsrc_t *s = all; s; s = s->next)
        if (!s->dead) {
            if (s->kind == LK_DEFER && s->on)
                return 0;
            if (s->kind == LK_TIMER && s->at < d)
                d = s->at;
        }
    return d;
}

void loop_fire_io(lsrc_t *s, int events) {
    if (!s->dead && s->io)
        s->io(s, s->fd, events, s->u);
}

void loop_fire_sig(int sig) {
    for (lsrc_t *s = all; s; s = s->next)
        if (!s->dead && s->kind == LK_SIG && s->sig == sig)
            s->fn(s, s->u);
}

void loop_fire_prepare(void) {
    for (lsrc_t *s = all; s; s = s->next)
        if (!s->dead && s->kind == LK_PREP)
            s->fn(s, s->u);
}

void loop_tick(void) {
    uint64_t now = loop_now();
    for (lsrc_t *s = all; s; s = s->next)
        if (!s->dead && s->kind == LK_TIMER && s->at <= now) {
            s->at = L_NEVER;
            s->fn(s, s->u);
            if (s->once)
                loop_free(s);
        }
    for (lsrc_t *s = all; s; s = s->next)
        if (!s->dead && s->kind == LK_DEFER && s->on)
            s->fn(s, s->u);
    if (!reap)
        return;
    reap = false;
    for (lsrc_t **p = &all; *p;) {
        lsrc_t *s = *p;
        if (s->dead) {
            *p = s->next;
            free(s);
        } else
            p = &s->next;
    }
}
