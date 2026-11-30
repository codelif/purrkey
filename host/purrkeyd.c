#include "purrkeyd.h"

#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

cat_state_t st;
bool verbose;

static lsrc_t *flush_src;
static uint64_t last_send;

void say(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

const char *run_path(const char *name) {
    static char p[4][256];
    static int k;
#ifdef __APPLE__
    // launchd agents don't always get TMPDIR, confstr gives the same per-user dir regardless
    static char tmp[200];
    const char *rt = confstr(_CS_DARWIN_USER_TEMP_DIR, tmp, sizeof tmp) ? tmp : NULL;
#else
    const char *rt = getenv("XDG_RUNTIME_DIR");
#endif
    char *o = p[k++ & 3];
    size_t n = rt ? strlen(rt) : 0;
    snprintf(o, sizeof p[0], "%s%s%s", rt ? rt : "/tmp", n && rt[n - 1] == '/' ? "" : "/", name);
    return o;
}

const char *state_path(const char *name) {
    static char p[512];
    const char *h = getenv("HOME");
#ifdef __APPLE__
    snprintf(p, sizeof p, "%s/Library/Application Support/purrkey", h ? h : "");
#else
    const char *xs = getenv("XDG_STATE_HOME");
    if (xs && *xs) {
        snprintf(p, sizeof p, "%s/purrkey", xs);
    } else {
        snprintf(p, sizeof p, "%s/.local/state", h ? h : "");
        mkdir(p, 0700);
        strncat(p, "/purrkey", sizeof p - strlen(p) - 1);
    }
#endif
    mkdir(p, 0700);
    size_t n = strlen(p);
    snprintf(p + n, sizeof p - n, "/%s", name);
    return p;
}

void flip_set(bool on) {
    st.flip = on;
    FILE *f = fopen(state_path("flip"), "w");
    if (!f || fputs(on ? "1\n" : "0\n", f) < 0 || fclose(f))
        say("flip: can't save %s", state_path("flip"));
    st_dirty(true);
}

static void flip_load(void) {
    FILE *f = fopen(state_path("flip"), "r");
    st.flip = f && fgetc(f) == '1';
    if (f)
        fclose(f);
}

static void send_state(void) {
    board_send(P_STATE, &st, sizeof st);
    last_send = loop_now();
}

static void on_flush(lsrc_t *s, void *u) {
    send_state();
    loop_timer_set(s, last_send + 1000000);
}

void st_dirty(bool now) {
    uint64_t t = loop_now(), at = last_send + 30000;
    if (now || t >= at) {
        send_state();
        loop_timer_set(flush_src, last_send + 1000000);
        return;
    }
    if (at < loop_timer_get(flush_src))
        loop_timer_set(flush_src, at);
}

static void on_signal(lsrc_t *s, void *u) { loop_exit(0); }

static bool lock(void) {
    int fd = open(run_path("purrkeyd.lock"), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    return fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) == 0;
}

int main(int argc, char **argv) {
    const char *self = strrchr(argv[0], '/');
    if (!strcmp(self ? self + 1 : argv[0], "purrkey"))
        return argc > 1 ? client_main(argc - 1, argv + 1) : usage();
    if (argc > 1 && argv[1][0] != '-' && strcmp(argv[1], "run"))
        return client_main(argc - 1, argv + 1);
    optind = argc > 1 && !strcmp(argv[1], "run") ? 2 : 1;
    for (int c; (c = getopt(argc, argv, "v")) != -1;) {
        if (c == 'v')
            verbose = true;
        else
            return usage();
    }
    if (optind < argc)
        return usage();
    flip_load();
    st.have |= H_FLIP;
    if (!lock())
        return fprintf(stderr, "purrkeyd: already running\n"), 1;
    setvbuf(stderr, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);

    if (loop_init() < 0)
        return 1;
    loop_signal(SIGTERM, on_signal, NULL);
    loop_signal(SIGINT, on_signal, NULL);
    flush_src = loop_timer(0, on_flush, NULL);

    struct {
        const char *name;
        int (*fn)(void);
    } parts[] = {
        {"board", board_init},
        {"control", ctl_init},
#ifdef __APPLE__
        {"audio", audio_init},
        {"music", music_init},
        {"desktop", desk_init},
        {"power", power_init},
        {"camera", cam_init},
#else
        {"pulse", pulse_init},
        {"dbus", bus_init},
        {"hyprland", hypr_init},
        {"system", sys_init},
        {"idle", idle_init},
        {"osu", osu_init},
#endif
        {"keys", keys_init},
    };
    for (size_t i = 0; i < sizeof parts / sizeof *parts; i++) {
        int r = parts[i].fn();
        if (r < 0)
            say("%s: disabled (%s)", parts[i].name, strerror(-r));
    }
    return loop_run() < 0;
}
