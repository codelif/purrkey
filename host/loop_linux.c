#include "loop_int.h"

#include <errno.h>
#include <signal.h>
#include <sys/epoll.h>
#include <sys/signalfd.h>
#include <sys/timerfd.h>
#include <unistd.h>

static int ep = -1, tfd = -1, sfd = -1;
static sigset_t sigs;
// epoll tags for the two internal fds, everything else carries its lsrc_t
static char tmark, smark;

static uint32_t to_ep(int e) { return (e & L_IN ? EPOLLIN : 0) | (e & L_OUT ? EPOLLOUT : 0); }

static int from_ep(uint32_t r) {
    return (r & EPOLLIN ? L_IN : 0) | (r & EPOLLOUT ? L_OUT : 0) | (r & EPOLLHUP ? L_HUP : 0) |
           (r & EPOLLERR ? L_ERR : 0);
}

int os_init(void) {
    sigemptyset(&sigs);
    ep = epoll_create1(EPOLL_CLOEXEC);
    tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    if (ep < 0 || tfd < 0)
        return -errno;
    struct epoll_event e = {.events = EPOLLIN, .data.ptr = &tmark};
    return epoll_ctl(ep, EPOLL_CTL_ADD, tfd, &e) < 0 ? -errno : 0;
}

int os_io_add(lsrc_t *s) {
    struct epoll_event e = {.events = to_ep(s->events), .data.ptr = s};
    return epoll_ctl(ep, EPOLL_CTL_ADD, s->fd, &e) < 0 ? -errno : 0;
}

void os_io_mod(lsrc_t *s) {
    struct epoll_event e = {.events = to_ep(s->events), .data.ptr = s};
    epoll_ctl(ep, EPOLL_CTL_MOD, s->fd, &e);
}

void os_io_del(lsrc_t *s) { epoll_ctl(ep, EPOLL_CTL_DEL, s->fd, NULL); }

int os_sig_add(lsrc_t *s) {
    sigaddset(&sigs, s->sig);
    if (sigprocmask(SIG_BLOCK, &sigs, NULL) < 0)
        return -errno;
    int f = signalfd(sfd, &sigs, SFD_NONBLOCK | SFD_CLOEXEC);
    if (f < 0)
        return -errno;
    if (sfd < 0) {
        sfd = f;
        struct epoll_event e = {.events = EPOLLIN, .data.ptr = &smark};
        if (epoll_ctl(ep, EPOLL_CTL_ADD, sfd, &e) < 0)
            return -errno;
    }
    return 0;
}

// the signal stays blocked, it just has nobody listening any more
void os_sig_del(lsrc_t *s) {}

void os_stop(void) {}

static void arm(uint64_t at) {
    struct itimerspec it = {.it_value = {at / 1000000, at % 1000000 * 1000}};
    timerfd_settime(tfd, TFD_TIMER_ABSTIME, &it, NULL);
}

int os_run(void) {
    struct epoll_event evs[32];
    while (!loop_stop) {
        loop_fire_prepare();
        uint64_t d = loop_deadline();
        int timeout = -1;
        if (d != L_NEVER && d <= loop_now()) {
            timeout = 0;
            arm(0);
        } else
            arm(d == L_NEVER ? 0 : d);
        int n = epoll_wait(ep, evs, 32, timeout);
        if (n < 0 && errno != EINTR)
            return -errno;
        for (int i = 0; i < n; i++) {
            void *p = evs[i].data.ptr;
            if (p == &tmark) {
                uint64_t x;
                if (read(tfd, &x, sizeof x) < 0) {
                }
            } else if (p == &smark) {
                struct signalfd_siginfo si;
                while (read(sfd, &si, sizeof si) == sizeof si)
                    loop_fire_sig(si.ssi_signo);
            } else
                loop_fire_io(p, from_ep(evs[i].events));
        }
        loop_tick();
    }
    return loop_code;
}
