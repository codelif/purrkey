#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <systemd/sd-device.h>
#include <termios.h>
#include <unistd.h>

#include "catd.h"

#define C_STATE 0xF0
#define MAXCLI 8

static int fd = -1;
static sd_event_source *io;
static uint8_t rx[2 * PROTO_MAX];
static size_t rx_n;
static bool rx_drop;
static int cli[MAXCLI];
static sd_event_source *cli_io[MAXCLI];

static void board_close(void) {
    if (fd < 0)
        return;
    io = sd_event_source_disable_unref(io);
    close(fd);
    fd = -1;
    say("board: disconnected");
}

void board_send(uint8_t type, const void *p, size_t n) {
    if (fd < 0 || n > PROTO_MAX)
        return;
    uint8_t raw[PROTO_MAX + 1], enc[PROTO_MAX + 4];
    raw[0] = type;
    memcpy(raw + 1, p, n);
    size_t m = cobs_encode(raw, n + 1, enc);
    enc[m++] = 0;
    if (write(fd, enc, m) < 0 && errno != EAGAIN)
        board_close();
}

static void packet(const uint8_t *p, size_t n) {
    if (p[0] == P_LOG)
        say("board: %.*s", (int)n - 1, p + 1);
    else if (p[0] == P_INFO && n == 1 + sizeof(cat_info_t)) {
        cat_info_t i;
        memcpy(&i, p + 1, sizeof i);
        if (i.version != PROTO_VERSION)
            say("board: protocol %u, expected %u", i.version, PROTO_VERSION);
        else if (verbose)
            say("board: protocol %u, %u tunables, up %u ms", i.version, i.ntunes, i.uptime_ms);
    }
    ctl_broadcast(p, n);
}

static int on_read(sd_event_source *s, int f, uint32_t revents, void *u) {
    uint8_t buf[256];
    ssize_t n = read(fd, buf, sizeof buf);
    if (n <= 0) {
        if (n < 0 && errno == EAGAIN)
            return 0;
        board_close();
        return 0;
    }
    for (ssize_t i = 0; i < n; i++) {
        if (buf[i]) {
            if (rx_n < sizeof rx)
                rx[rx_n++] = buf[i];
            else
                rx_drop = true;
            continue;
        }
        uint8_t out[sizeof rx];
        long m = rx_drop ? -1 : cobs_decode(rx, rx_n, out);
        if (m > 0)
            packet(out, m);
        rx_n = 0;
        rx_drop = false;
    }
    return 0;
}

static void board_open(void) {
    if (fd >= 0)
        return;
    int f = open(BOARD_PATH, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (f < 0)
        return;
    struct termios t;
    if (tcgetattr(f, &t) == 0) {
        cfmakeraw(&t);
        cfsetspeed(&t, B115200);
        tcsetattr(f, TCSANOW, &t);
    }
    tcflush(f, TCIOFLUSH);
    fd = f;
    rx_n = 0;
    rx_drop = false;
    sd_event_add_io(ev, &io, fd, EPOLLIN, on_read, NULL);
    say("board: connected");
    board_send(P_HELLO, NULL, 0);
    st_dirty(true);
}

static int on_udev(sd_device_monitor *m, sd_device *d, void *u) {
    sd_device_action_t a;
    if (sd_device_get_action(d, &a) < 0)
        return 0;
    if (a == SD_DEVICE_ADD)
        board_open();
    else if (a == SD_DEVICE_REMOVE && fd >= 0 && access(BOARD_PATH, F_OK) < 0)
        board_close();
    return 0;
}

int board_init(void) {
    sd_device_monitor *m;
    int r = sd_device_monitor_new(&m);
    if (r < 0)
        return r;
    sd_device_monitor_filter_add_match_subsystem_devtype(m, "tty", NULL);
    sd_device_monitor_attach_event(m, ev);
    if ((r = sd_device_monitor_start(m, on_udev, NULL)) < 0)
        return r;
    board_open();
    if (fd < 0)
        say("board: not connected, waiting");
    return 0;
}

static const char *ctl_path(void) {
    static char p[100];
    const char *rt = getenv("XDG_RUNTIME_DIR");
    snprintf(p, sizeof p, "%s/catd.sock", rt ? rt : "/tmp");
    return p;
}

static void cli_drop(int i) {
    cli_io[i] = sd_event_source_disable_unref(cli_io[i]);
    close(cli[i]);
    cli[i] = -1;
}

void ctl_broadcast(const uint8_t *p, size_t n) {
    for (int i = 0; i < MAXCLI; i++)
        if (cli[i] >= 0 && send(cli[i], p, n, MSG_DONTWAIT | MSG_NOSIGNAL) < 0 && errno != EAGAIN)
            cli_drop(i);
}

static int on_cli(sd_event_source *s, int f, uint32_t revents, void *u) {
    int i = (int)(intptr_t)u;
    uint8_t p[PROTO_MAX + 1];
    ssize_t n = recv(f, p, sizeof p, MSG_DONTWAIT);
    if (n <= 0) {
        if (n < 0 && errno == EAGAIN)
            return 0;
        cli_drop(i);
        return 0;
    }
    if (p[0] == C_STATE) {
        uint8_t r[1 + sizeof st] = {C_STATE};
        memcpy(r + 1, &st, sizeof st);
        send(f, r, sizeof r, MSG_DONTWAIT | MSG_NOSIGNAL);
    } else if (p[0] >= P_HELLO && p[0] < P_LOG)
        board_send(p[0], p + 1, n - 1);
    return 0;
}

static int on_accept(sd_event_source *s, int lf, uint32_t revents, void *u) {
    int c = accept4(lf, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
    if (c < 0)
        return 0;
    for (int i = 0; i < MAXCLI; i++)
        if (cli[i] < 0) {
            cli[i] = c;
            sd_event_add_io(ev, &cli_io[i], c, EPOLLIN, on_cli, (void *)(intptr_t)i);
            return 0;
        }
    close(c);
    return 0;
}

int ctl_init(void) {
    for (int i = 0; i < MAXCLI; i++)
        cli[i] = -1;
    int s = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    snprintf(a.sun_path, sizeof a.sun_path, "%s", ctl_path());
    unlink(a.sun_path);
    if (bind(s, (void *)&a, sizeof a) < 0 || listen(s, 4) < 0) {
        int e = errno;
        close(s);
        return -e;
    }
    return sd_event_add_io(ev, NULL, s, EPOLLIN, on_accept, NULL);
}

static int cli_fd = -1;

static void csend(uint8_t type, const void *p, size_t n) {
    uint8_t b[PROTO_MAX + 1] = {type};
    memcpy(b + 1, p, n);
    send(cli_fd, b, n + 1, MSG_NOSIGNAL);
}

static ssize_t crecv(uint8_t *b, size_t n, int ms) {
    struct timeval tv = {ms / 1000, ms % 1000 * 1000};
    setsockopt(cli_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    return recv(cli_fd, b, n, 0);
}

static int tunes(cat_tune_t *t) {
    csend(P_TUNE_LIST, NULL, 0);
    uint8_t b[PROTO_MAX + 1];
    ssize_t n;
    int count = -1, got = 0;
    while ((count < 0 || got < count) && (n = crecv(b, sizeof b, 1000)) > 0) {
        if (b[0] == P_INFO && n == 1 + sizeof(cat_info_t))
            count = ((cat_info_t *)(b + 1))->ntunes;
        else if (b[0] == P_TUNE_ITEM && n == 1 + sizeof(cat_tune_t)) {
            cat_tune_t *it = (cat_tune_t *)(b + 1);
            if (it->id < 64)
                t[it->id] = *it, got++;
        }
    }
    return count < 0 || got < count ? -1 : count;
}

static void print_tune(const cat_tune_t *t) { printf("%-14.20s %8g   [%g .. %g]\n", t->name, t->value, t->min, t->max); }

int usage(void) {
    fputs("usage: catd [run] [-v] [-f]     run the daemon, -f/--flip shows the cat upside down\n"
          "       catd tune               list tunables\n"
          "       catd tune NAME VALUE    set a tunable live\n"
          "       catd save | reset       save tunables to flash, or reset to defaults\n"
          "       catd theme [NAME]       list themes, or switch live (catd save keeps it)\n"
          "       catd state              show what the daemon is sending\n"
          "       catd log                follow board logs\n",
          stderr);
    return 2;
}

int client_main(int argc, char **argv) {
    const char *cmd = argv[0];
    cli_fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    snprintf(a.sun_path, sizeof a.sun_path, "%s", ctl_path());
    if (strcmp(cmd, "tune") && strcmp(cmd, "save") && strcmp(cmd, "reset") && strcmp(cmd, "state") && strcmp(cmd, "theme") &&
        strcmp(cmd, "log"))
        return usage();
    if (connect(cli_fd, (void *)&a, sizeof a) < 0) {
        fprintf(stderr, "catd: daemon not running (%s)\n", strerror(errno));
        return 1;
    }
    uint8_t b[PROTO_MAX + 1];
    ssize_t n;
    cat_tune_t t[64];

    if (!strcmp(cmd, "tune") && argc == 1) {
        int c = tunes(t);
        if (c < 0)
            return fprintf(stderr, "catd: no answer from board\n"), 1;
        for (int i = 0; i < c; i++)
            print_tune(&t[i]);
    } else if (!strcmp(cmd, "tune") && argc == 3) {
        int c = tunes(t);
        if (c < 0)
            return fprintf(stderr, "catd: no answer from board\n"), 1;
        char *end;
        float v = strtof(argv[2], &end);
        if (*end)
            return usage();
        for (int i = 0; i < c; i++)
            if (!strncmp(t[i].name, argv[1], sizeof t[i].name)) {
                cat_tune_set_t s = {i, v};
                csend(P_TUNE_SET, &s, sizeof s);
                while ((n = crecv(b, sizeof b, 1000)) > 0)
                    if (b[0] == P_TUNE_ITEM && b[1] == i)
                        return print_tune((cat_tune_t *)(b + 1)), 0;
                return fprintf(stderr, "catd: rejected\n"), 1;
            }
        return fprintf(stderr, "catd: no tunable named %s\n", argv[1]), 1;
    } else if (!strcmp(cmd, "theme") && argc <= 2) {
        static const char *names[] = {THEME_NAMES};
        int c = tunes(t), id = -1;
        if (c < 0)
            return fprintf(stderr, "catd: no answer from board\n"), 1;
        for (int i = 0; i < c; i++)
            if (!strncmp(t[i].name, "theme", sizeof t[i].name))
                id = i;
        if (id < 0)
            return fprintf(stderr, "catd: board has no themes\n"), 1;
        if (argc == 1) {
            for (int i = 0; i < THEME_COUNT; i++)
                printf("%s %s\n", i == (int)(t[id].value + 0.5f) ? "*" : " ", names[i]);
            return 0;
        }
        for (int i = 0; i < THEME_COUNT; i++)
            if (!strcmp(names[i], argv[1])) {
                cat_tune_set_t s = {id, i};
                csend(P_TUNE_SET, &s, sizeof s);
                return 0;
            }
        return fprintf(stderr, "catd: no theme named %s\n", argv[1]), 1;
    } else if (!strcmp(cmd, "save")) {
        csend(P_TUNE_SAVE, NULL, 0);
        while ((n = crecv(b, sizeof b, 2000)) > 0)
            if (b[0] == P_LOG)
                return printf("%.*s\n", (int)n - 1, b + 1), 0;
        return fprintf(stderr, "catd: no answer from board\n"), 1;
    } else if (!strcmp(cmd, "reset")) {
        csend(P_TUNE_RESET, NULL, 0);
        int c = tunes(t);
        if (c < 0)
            return fprintf(stderr, "catd: no answer from board\n"), 1;
        puts("reset to defaults (not saved)");
    } else if (!strcmp(cmd, "state")) {
        csend(C_STATE, NULL, 0);
        if ((n = crecv(b, sizeof b, 1000)) != 1 + sizeof st || b[0] != C_STATE)
            return 1;
        cat_state_t s;
        memcpy(&s, b + 1, sizeof s);
        printf("have %03x\nvolume %u muted %u\nbright %u\nplaying %u level %u beats %u beat_ms %u\nkeys %u\n"
               "workspace %d\ncursor %u %u\nnotes %u open %u\nbattery %u charging %u\ntemp %u\n"
               "idle %u suspend %u\nmic %u cam %u\npower %u\nflip %u\n",
               s.have, s.volume, s.muted, s.bright, s.playing, s.level, s.beats, s.beat_ms, s.keys, s.workspace,
               s.cur_x, s.cur_y, s.notes, s.notes_open, s.battery, s.charging, s.temp, s.idle, s.suspend, s.mic,
               s.cam, s.power, s.flip);
    } else if (!strcmp(cmd, "log")) {
        while ((n = crecv(b, sizeof b, 0)) > 0)
            if (b[0] == P_LOG)
                printf("%.*s\n", (int)n - 1, b + 1), fflush(stdout);
    } else
        return usage();
    return 0;
}
