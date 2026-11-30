#include <errno.h>
#include <signal.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "purrkeyd.h"

#define C_STATE 0xF0
#define C_FLIP 0xF1
#define MAXCLI 8

// cobs frames end in a zero byte, same framing on the serial link and the control socket
typedef struct {
    uint8_t b[2 * PROTO_MAX + 8];
    size_t n;
    bool drop;
} defr_t;

// eats input until one whole frame is decoded into out, returns its size or -1 once input runs dry
static long defr(defr_t *d, const uint8_t **in, size_t *n, uint8_t *out) {
    while (*n) {
        uint8_t c = *(*in)++;
        (*n)--;
        if (c) {
            if (d->n < sizeof d->b)
                d->b[d->n++] = c;
            else
                d->drop = true;
            continue;
        }
        long m = d->drop ? -1 : cobs_decode(d->b, d->n, out);
        d->n = 0;
        d->drop = false;
        if (m > 0)
            return m;
    }
    return -1;
}

static size_t frame(uint8_t type, const void *p, size_t n, uint8_t *enc) {
    uint8_t raw[PROTO_MAX + 1 + sizeof(cat_state_t)];
    if (n > sizeof raw - 1)
        n = sizeof raw - 1;
    raw[0] = type;
    if (n)
        memcpy(raw + 1, p, n);
    size_t m = cobs_encode(raw, n + 1, enc);
    enc[m++] = 0;
    return m;
}

#define ENC_MAX (PROTO_MAX + sizeof(cat_state_t) + 8)

static void nonblock(int f) {
    fcntl(f, F_SETFL, fcntl(f, F_GETFL) | O_NONBLOCK);
    fcntl(f, F_SETFD, FD_CLOEXEC);
}

static int fd = -1;
static lsrc_t *io;
static defr_t rx;
static int mg_owner = -1;

static void cli_send(int i, const uint8_t *p, size_t n);

bool board_attached(void) { return fd >= 0; }

static uint8_t txq[1 << 16];
static size_t txq_n;
static bool tx_full_said;

void board_detach(void) {
    if (fd < 0)
        return;
    txq_n = 0;
    loop_free(io);
    io = NULL;
    close(fd);
    fd = -1;
    say("board: disconnected");
}

static void flush(void) {
    while (txq_n) {
        ssize_t w = write(fd, txq, txq_n);
        if (w < 0) {
            if (errno == EAGAIN)
                break;
            say("board: write: %s", strerror(errno));
            board_detach();
            return;
        }
        memmove(txq, txq + w, txq_n - w);
        txq_n -= w;
    }
    loop_io_set(io, L_IN | (txq_n ? L_OUT : 0));
}

// frames queue whole so a short write never splits one
void board_send(uint8_t type, const void *p, size_t n) {
    if (fd < 0 || n > PROTO_MAX)
        return;
    uint8_t enc[ENC_MAX];
    size_t m = frame(type, p, n, enc);
    if (txq_n + m > sizeof txq) {
        if (!tx_full_said)
            say("board: send queue full, dropping");
        tx_full_said = true;
        return;
    }
    tx_full_said = false;
    memcpy(txq + txq_n, enc, m);
    txq_n += m;
    flush();
}

__attribute__((weak)) void notice_prompt(const cat_prompt_evt_t *e) {}
__attribute__((weak)) void clip_code(const cat_to_value_t *v) {}
__attribute__((weak)) void osu_resync(void) {}

static lsrc_t *tsync;

static void send_time(lsrc_t *s, void *u) {
    if (fd < 0)
        return;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    cat_time_t t = {(int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000};
    board_send(P_TIME, &t, sizeof t);
    loop_timer_set(tsync, loop_now() + 600000000ull);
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
    if (p[0] == P_TO_PUSH) {
        cat_to_value_t v;
        if (n == 1 + sizeof v) {
            memcpy(&v, p + 1, sizeof v);
            clip_code(&v);
            memset(&v, 0, sizeof v);
        }
        return;
    }
    if (p[0] == P_PROMPT_EVT && n == 1 + sizeof(cat_prompt_evt_t)) {
        cat_prompt_evt_t e;
        memcpy(&e, p + 1, sizeof e);
        notice_prompt(&e);
    }
    if (P_MG_REPLY(p[0])) {
        if (mg_owner >= 0)
            cli_send(mg_owner, p, n);
        return;
    }
    ctl_broadcast(p, n);
}

static void on_read(lsrc_t *s, int f, int events, void *u) {
    if (events & L_OUT) {
        flush();
        if (fd < 0 || !(events & L_IN))
            return;
    }
    uint8_t buf[256], out[sizeof rx.b];
    ssize_t n = read(f, buf, sizeof buf);
    if (n <= 0) {
        if (n < 0 && errno == EAGAIN)
            return;
        say("board: read: %s", n ? strerror(errno) : "eof");
        board_detach();
        return;
    }
    const uint8_t *in = buf;
    size_t left = n;
    long m;
    while ((m = defr(&rx, &in, &left, out)) > 0)
        packet(out, m);
}

void board_attach(int f) {
    if (fd >= 0) {
        close(f);
        return;
    }
    nonblock(f);
    fd = f;
    rx.n = 0;
    rx.drop = false;
    io = loop_io(fd, L_IN, on_read, NULL);
    say("board: connected");
    board_send(P_HELLO, NULL, 0);
    if (!tsync)
        tsync = loop_timer(loop_now(), send_time, NULL);
    else
        loop_timer_set(tsync, loop_now());
    st_dirty(true);
    osu_resync();
}

static struct {
    int fd;
    lsrc_t *io;
    defr_t rx;
} cli[MAXCLI];

static void cli_drop(int i) {
    if (mg_owner == i) {
        board_send(P_MG_CANCEL, NULL, 0);
        mg_owner = -1;
    }
    loop_free(cli[i].io);
    close(cli[i].fd);
    cli[i].fd = -1;
}

// partial writes would wreck the framing for that client, so it gets dropped instead
static void cli_send(int i, const uint8_t *p, size_t n) {
    uint8_t enc[ENC_MAX];
    size_t m = frame(p[0], p + 1, n - 1, enc);
    ssize_t r = send(cli[i].fd, enc, m, MSG_DONTWAIT | MSG_NOSIGNAL);
    if (r < 0 ? errno != EAGAIN : (size_t)r != m)
        cli_drop(i);
}

void ctl_broadcast(const uint8_t *p, size_t n) {
    for (int i = 0; i < MAXCLI; i++)
        if (cli[i].fd >= 0)
            cli_send(i, p, n);
}

static void on_cli(lsrc_t *s, int f, int events, void *u) {
    int i = (int)(intptr_t)u;
    uint8_t buf[256], p[sizeof rx.b];
    ssize_t n = recv(f, buf, sizeof buf, MSG_DONTWAIT);
    if (n <= 0) {
        if (n < 0 && errno == EAGAIN)
            return;
        cli_drop(i);
        return;
    }
    const uint8_t *in = buf;
    size_t left = n;
    long m;
    while (cli[i].fd >= 0 && (m = defr(&cli[i].rx, &in, &left, p)) > 0) {
        if (p[0] == C_STATE) {
            uint8_t r[1 + sizeof st] = {C_STATE};
            memcpy(r + 1, &st, sizeof st);
            cli_send(i, r, sizeof r);
        } else if (p[0] == C_FLIP && m == 2) {
            flip_set(p[1] > 1 ? !st.flip : p[1]);
            uint8_t r[2] = {C_FLIP, st.flip};
            cli_send(i, r, sizeof r);
        } else if (p[0] >= P_HELLO && p[0] < P_LOG) {
            if (p[0] >= P_MG_FIRST && p[0] <= P_MG_LAST)
                mg_owner = i;
            board_send(p[0], p + 1, m - 1);
        }
    }
}

static void on_accept(lsrc_t *s, int lf, int events, void *u) {
    int c = accept(lf, NULL, NULL);
    if (c < 0)
        return;
    nonblock(c);
    for (int i = 0; i < MAXCLI; i++)
        if (cli[i].fd < 0) {
            cli[i].fd = c;
            cli[i].rx.n = 0;
            cli[i].rx.drop = false;
            cli[i].io = loop_io(c, L_IN, on_cli, (void *)(intptr_t)i);
            return;
        }
    close(c);
}

int ctl_init(void) {
    for (int i = 0; i < MAXCLI; i++)
        cli[i].fd = -1;
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s < 0)
        return -errno;
    nonblock(s);
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    snprintf(a.sun_path, sizeof a.sun_path, "%s", run_path("purrkeyd.sock"));
    unlink(a.sun_path);
    if (bind(s, (void *)&a, sizeof a) < 0 || listen(s, 4) < 0) {
        int e = errno;
        close(s);
        return -e;
    }
    return loop_io(s, L_IN, on_accept, NULL) ? 0 : -ENOMEM;
}

static int cli_fd = -1;
static defr_t crx;
static uint8_t cin[256];
static const uint8_t *cin_p;
static size_t cin_n;

void csend(uint8_t type, const void *p, size_t n) {
    uint8_t enc[ENC_MAX];
    size_t m = frame(type, p, n, enc);
    send(cli_fd, enc, m, MSG_NOSIGNAL);
}

ssize_t crecv(uint8_t *b, size_t n, int ms) {
    struct timeval tv = {ms / 1000, ms % 1000 * 1000};
    setsockopt(cli_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    uint8_t out[sizeof crx.b];
    for (;;) {
        long m = defr(&crx, &cin_p, &cin_n, out);
        if (m > 0) {
            if ((size_t)m > n)
                continue;
            memcpy(b, out, m);
            return m;
        }
        ssize_t r = recv(cli_fd, cin, sizeof cin, 0);
        if (r <= 0)
            return -1;
        cin_p = cin;
        cin_n = r;
    }
}

static uint16_t pid;

static void prompt_abort(int sig) {
    csend(P_PROMPT_CANCEL, &pid, sizeof pid);
    _exit(3);
}

static int prompt_cmd(int argc, char **argv) {
    static const char *kinds[] = {[PK_PASSKEY] = "passkey", [PK_GPG] = "gpg", [PK_TOTP] = "totp"};
    static const char *res[] = {[PR_APPROVE] = "approved", [PR_DECLINE] = "declined", [PR_TIMEOUT] = "timed out",
                                [PR_CANCEL] = "cancelled", [PR_BUSY] = "busy"};
    cat_prompt_t q = {0, 0, 300};
    for (int i = 1; i < 4; i++)
        if (argc > 1 && !strcmp(argv[1], kinds[i]))
            q.kind = i;
    if (!q.kind || argc > 3)
        return usage();
    if (argc == 3) {
        char *end;
        float sec = strtof(argv[2], &end);
        if (*end || sec <= 0 || sec > 600)
            return usage();
        q.timeout_ds = sec * 10;
    }
    struct timeval tv;
    gettimeofday(&tv, NULL);
    pid = q.id = (tv.tv_usec ^ getpid()) & 0x7fff;
    signal(SIGINT, prompt_abort);
    signal(SIGTERM, prompt_abort);
    csend(P_PROMPT, &q, sizeof q);
    uint8_t b[PROTO_MAX + 1];
    ssize_t n;
    while ((n = crecv(b, sizeof b, q.timeout_ds * 100 + 3000)) > 0)
        if (b[0] == P_PROMPT_DONE && n == 1 + sizeof(cat_prompt_done_t)) {
            cat_prompt_done_t d;
            memcpy(&d, b + 1, sizeof d);
            if (d.id != pid)
                continue;
            puts(d.result < sizeof res / sizeof *res && res[d.result] ? res[d.result] : "?");
            return d.result == PR_APPROVE ? 0 : d.result == PR_DECLINE ? 1 : d.result == PR_TIMEOUT ? 2 : 3;
        }
    return fprintf(stderr, "purrkey: no answer from board\n"), 3;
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
    fputs("usage: purrkeyd [-v]              run the daemon\n"
          "       purrkey tune               list tunables\n"
          "       purrkey tune NAME VALUE    set a tunable live\n"
          "       purrkey save | reset       save tunables to flash, or reset to defaults\n"
          "       purrkey theme [NAME]       list themes, or switch live (purrkey save keeps it)\n"
          "       purrkey flip [on|off]      toggle or set the upside down screen, remembered\n"
          "       purrkey state              show what the daemon is sending\n"
          "       purrkey log                follow board logs\n"
          "       purrkey prompt KIND [SEC]  test prompt: passkey, gpg or totp, default 30 s\n"
          "       purrkey passkeys [-t]      list passkeys on the board, -t for tab separated\n"
          "       purrkey passkeys delete N  delete passkey N, confirmed on the board\n"
          "       purrkey passkeys pick      rofi picker\n"
          "       purrkey backup [-o PATH]   gpg encrypted backup, -o - for stdout\n"
          "       purrkey restore FILE       restore a backup, needs a fresh plug-in\n"
          "       purrkey totp [-t]          list totp accounts, -t for tab separated\n"
          "       purrkey totp code N        print the code for account N, confirmed on the board\n"
          "       purrkey totp delete N      delete account N, confirmed on the board\n"
          "       purrkey totp import [FILE] add accounts from otpauth uris or qr codes, no FILE opens a wizard\n"
          "       purrkey totp pick          rofi picker\n",
          stderr);
    return 2;
}

int client_main(int argc, char **argv) {
    const char *cmd = argv[0];
    cli_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    snprintf(a.sun_path, sizeof a.sun_path, "%s", run_path("purrkeyd.sock"));
    if (strcmp(cmd, "tune") && strcmp(cmd, "save") && strcmp(cmd, "reset") && strcmp(cmd, "state") && strcmp(cmd, "theme") && strcmp(cmd, "flip") &&
        strcmp(cmd, "log") && strcmp(cmd, "prompt") && strcmp(cmd, "passkeys") && strcmp(cmd, "backup") &&
        strcmp(cmd, "restore") && strcmp(cmd, "totp"))
        return usage();
    if (connect(cli_fd, (void *)&a, sizeof a) < 0) {
        fprintf(stderr, "purrkey: daemon not running (%s)\n", strerror(errno));
        return 1;
    }
    uint8_t b[PROTO_MAX + 1];
    ssize_t n;
    cat_tune_t t[64];

    if (!strcmp(cmd, "prompt"))
        return prompt_cmd(argc, argv);
    if (!strcmp(cmd, "passkeys"))
        return passkeys_cmd(argc, argv);
    if (!strcmp(cmd, "backup"))
        return backup_cmd(argc, argv);
    if (!strcmp(cmd, "restore"))
        return restore_cmd(argc, argv);
    if (!strcmp(cmd, "totp"))
        return totp_cmd(argc, argv);
    if (!strcmp(cmd, "tune") && argc == 1) {
        int c = tunes(t);
        if (c < 0)
            return fprintf(stderr, "purrkey: no answer from board\n"), 1;
        for (int i = 0; i < c; i++)
            print_tune(&t[i]);
    } else if (!strcmp(cmd, "tune") && argc == 3) {
        int c = tunes(t);
        if (c < 0)
            return fprintf(stderr, "purrkey: no answer from board\n"), 1;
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
                return fprintf(stderr, "purrkey: rejected\n"), 1;
            }
        return fprintf(stderr, "purrkey: no tunable named %s\n", argv[1]), 1;
    } else if (!strcmp(cmd, "theme") && argc <= 2) {
        static const char *names[] = {THEME_NAMES};
        int c = tunes(t), id = -1;
        if (c < 0)
            return fprintf(stderr, "purrkey: no answer from board\n"), 1;
        for (int i = 0; i < c; i++)
            if (!strncmp(t[i].name, "theme", sizeof t[i].name))
                id = i;
        if (id < 0)
            return fprintf(stderr, "purrkey: board has no themes\n"), 1;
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
        return fprintf(stderr, "purrkey: no theme named %s\n", argv[1]), 1;
    } else if (!strcmp(cmd, "flip") && argc <= 2) {
        uint8_t v = 2;
        if (argc == 2 && strcmp(argv[1], "on") && strcmp(argv[1], "off"))
            return usage();
        if (argc == 2)
            v = !strcmp(argv[1], "on");
        csend(C_FLIP, &v, 1);
        while ((n = crecv(b, sizeof b, 1000)) > 0)
            if (b[0] == C_FLIP && n == 2)
                return printf("flip %s\n", b[1] ? "on" : "off"), 0;
        return fprintf(stderr, "purrkey: no answer from daemon\n"), 1;
    } else if (!strcmp(cmd, "save")) {
        csend(P_TUNE_SAVE, NULL, 0);
        while ((n = crecv(b, sizeof b, 2000)) > 0)
            if (b[0] == P_LOG)
                return printf("%.*s\n", (int)n - 1, b + 1), 0;
        return fprintf(stderr, "purrkey: no answer from board\n"), 1;
    } else if (!strcmp(cmd, "reset")) {
        csend(P_TUNE_RESET, NULL, 0);
        int c = tunes(t);
        if (c < 0)
            return fprintf(stderr, "purrkey: no answer from board\n"), 1;
        puts("reset to defaults (not saved)");
    } else if (!strcmp(cmd, "state")) {
        csend(C_STATE, NULL, 0);
        if ((n = crecv(b, sizeof b, 1000)) != 1 + sizeof st || b[0] != C_STATE)
            return 1;
        cat_state_t s;
        memcpy(&s, b + 1, sizeof s);
        printf("have %03x\nvolume %u muted %u\nbright %u\nplaying %u level %u beats %u beat_ms %u\nkeys %u\n"
               "workspace %d\ncursor %u %u\nnotes %u open %u\nbattery %u charging %u\ntemp %u\n"
               "idle %u suspend %u\nmic %u cam %u\npower %u\nflip %u\nws_dir %d\n",
               s.have, s.volume, s.muted, s.bright, s.playing, s.level, s.beats, s.beat_ms, s.keys, s.workspace,
               s.cur_x, s.cur_y, s.notes, s.notes_open, s.battery, s.charging, s.temp, s.idle, s.suspend, s.mic,
               s.cam, s.power, s.flip, s.ws_dir);
    } else if (!strcmp(cmd, "log")) {
        while ((n = crecv(b, sizeof b, 0)) > 0)
            if (b[0] == P_LOG)
                printf("%.*s\n", (int)n - 1, b + 1), fflush(stdout);
    } else
        return usage();
    return 0;
}
