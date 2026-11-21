#include "catd.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <getopt.h>
#include <stdlib.h>
#include <sys/file.h>

sd_event *ev;
cat_state_t st;
bool verbose;

static sd_event_source *flush_src;
static uint64_t last_send;

void say(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

static uint64_t now_us(void) {
    uint64_t t;
    sd_event_now(ev, CLOCK_MONOTONIC, &t);
    return t;
}

static void send_state(void) {
    board_send(P_STATE, &st, sizeof st);
    last_send = now_us();
}

static int on_flush(sd_event_source *s, uint64_t usec, void *u) {
    send_state();
    sd_event_source_set_time(s, last_send + 1000000);
    return 0;
}

void st_dirty(bool now) {
    uint64_t t = now_us(), at = last_send + 30000;
    if (now || t >= at) {
        send_state();
        sd_event_source_set_time(flush_src, last_send + 1000000);
        return;
    }
    uint64_t cur;
    sd_event_source_get_time(flush_src, &cur);
    if (at < cur)
        sd_event_source_set_time(flush_src, at);
}

static int on_signal(sd_event_source *s, const struct signalfd_siginfo *si, void *u) {
    return sd_event_exit(ev, 0);
}

static bool lock(void) {
    char p[256];
    const char *rt = getenv("XDG_RUNTIME_DIR");
    snprintf(p, sizeof p, "%s/catd.lock", rt ? rt : "/tmp");
    int fd = open(p, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    return fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) == 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && argv[1][0] != '-' && strcmp(argv[1], "run"))
        return client_main(argc - 1, argv + 1);
    static const struct option longs[] = {{"flip", no_argument, NULL, 'f'}, {0}};
    optind = argc > 1 && !strcmp(argv[1], "run") ? 2 : 1;
    for (int c; (c = getopt_long(argc, argv, "vf", longs, NULL)) != -1;) {
        if (c == 'v')
            verbose = true;
        else if (c == 'f')
            st.flip = 1;
        else
            return usage();
    }
    if (optind < argc)
        return usage();
    st.have |= H_FLIP;
    if (!lock())
        return fprintf(stderr, "catd: already running\n"), 1;
    setvbuf(stderr, NULL, _IOLBF, 0);

    if (sd_event_default(&ev) < 0)
        return 1;
    sd_event_add_signal(ev, NULL, SIGTERM | SD_EVENT_SIGNAL_PROCMASK, on_signal, NULL);
    sd_event_add_signal(ev, NULL, SIGINT | SD_EVENT_SIGNAL_PROCMASK, on_signal, NULL);
    sd_event_add_time(ev, &flush_src, CLOCK_MONOTONIC, 0, 5000, on_flush, NULL);
    sd_event_source_set_enabled(flush_src, SD_EVENT_ON);

    struct {
        const char *name;
        int (*fn)(void);
    } parts[] = {{"board", board_init}, {"control", ctl_init}, {"pulse", pulse_init}, {"dbus", bus_init},
                 {"hyprland", hypr_init}, {"system", sys_init}, {"idle", idle_init}, {"keys", keys_init}};
    for (size_t i = 0; i < sizeof parts / sizeof *parts; i++) {
        int r = parts[i].fn();
        if (r < 0)
            say("%s: disabled (%s)", parts[i].name, strerror(-r));
    }
    return sd_event_loop(ev) < 0;
}
