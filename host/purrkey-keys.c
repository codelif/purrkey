#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <systemd/sd-daemon.h>
#include <unistd.h>

#include "loop.h"

#define NAME "keyd virtual keyboard"
#define BATCH_US 50000
#define MAXCLI 4

static lsrc_t *flush;
static int cli[MAXCLI] = {-1, -1, -1, -1};
static uint16_t pending;

static int find_kbd(void) {
    DIR *d = opendir("/dev/input");
    struct dirent *de;
    char p[300], name[64];
    int found = -1;
    while (d && found < 0 && (de = readdir(d))) {
        if (strncmp(de->d_name, "event", 5))
            continue;
        snprintf(p, sizeof p, "/dev/input/%s", de->d_name);
        int fd = open(p, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            continue;
        if (ioctl(fd, EVIOCGNAME(sizeof name), name) > 0 && !strcmp(name, NAME))
            found = fd;
        else
            close(fd);
    }
    if (d)
        closedir(d);
    return found;
}

// stream socket, so a short write would split a count, drop that client instead
static void on_flush(lsrc_t *s, void *u) {
    for (int i = 0; i < MAXCLI; i++) {
        if (cli[i] < 0)
            continue;
        ssize_t r = send(cli[i], &pending, sizeof pending, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (r < 0 ? errno != EAGAIN : r != sizeof pending) {
            close(cli[i]);
            cli[i] = -1;
        }
    }
    pending = 0;
}

static void on_input(lsrc_t *s, int fd, int re, void *u) {
    struct input_event e[64];
    ssize_t n = read(fd, e, sizeof e);
    if (n < 0 && errno == EAGAIN)
        return;
    if (n <= 0) {
        loop_exit(1);
        return;
    }
    uint16_t before = pending;
    for (size_t i = 0; i < n / sizeof *e; i++)
        if (e[i].type == EV_KEY && e[i].value == 1 && e[i].code < BTN_MISC && pending < 0xFFFF)
            pending++;
    if (!before && pending)
        loop_timer_set(flush, loop_now() + BATCH_US);
    memset(e, 0, sizeof e);
}

static void on_accept(lsrc_t *s, int lf, int re, void *u) {
    int c = accept4(lf, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
    if (c < 0)
        return;
    for (int i = 0; i < MAXCLI; i++)
        if (cli[i] < 0) {
            cli[i] = c;
            return;
        }
    close(c);
}

int main(void) {
    if (sd_listen_fds(1) != 1) {
        fprintf(stderr, "purrkey-keys: expected one socket from systemd\n");
        return 1;
    }
    int kbd = find_kbd();
    if (kbd < 0) {
        fprintf(stderr, "purrkey-keys: no \"%s\" readable\n", NAME);
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);
    if (loop_init() < 0)
        return 1;
    loop_io(SD_LISTEN_FDS_START, L_IN, on_accept, NULL);
    loop_io(kbd, L_IN, on_input, NULL);
    flush = loop_timer(L_NEVER, on_flush, NULL);
    return loop_run();
}
