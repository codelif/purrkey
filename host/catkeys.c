#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <systemd/sd-daemon.h>
#include <systemd/sd-event.h>
#include <unistd.h>

#define NAME "keyd virtual keyboard"
#define BATCH_US 50000
#define MAXCLI 4

static sd_event *ev;
static sd_event_source *flush;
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

static int on_flush(sd_event_source *s, uint64_t u, void *x) {
    for (int i = 0; i < MAXCLI; i++)
        if (cli[i] >= 0 && send(cli[i], &pending, sizeof pending, MSG_DONTWAIT | MSG_NOSIGNAL) < 0 &&
            errno != EAGAIN) {
            close(cli[i]);
            cli[i] = -1;
        }
    pending = 0;
    return 0;
}

static int on_input(sd_event_source *s, int fd, uint32_t re, void *u) {
    struct input_event e[64];
    ssize_t n = read(fd, e, sizeof e);
    if (n < 0 && errno == EAGAIN)
        return 0;
    if (n <= 0)
        return sd_event_exit(ev, 1);
    uint16_t before = pending;
    for (size_t i = 0; i < n / sizeof *e; i++)
        if (e[i].type == EV_KEY && e[i].value == 1 && e[i].code < BTN_MISC && pending < 0xFFFF)
            pending++;
    if (!before && pending) {
        uint64_t t;
        sd_event_now(ev, CLOCK_MONOTONIC, &t);
        sd_event_source_set_time(flush, t + BATCH_US);
        sd_event_source_set_enabled(flush, SD_EVENT_ONESHOT);
    }
    memset(e, 0, sizeof e);
    return 0;
}

static int on_accept(sd_event_source *s, int lf, uint32_t re, void *u) {
    int c = accept4(lf, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
    if (c < 0)
        return 0;
    for (int i = 0; i < MAXCLI; i++)
        if (cli[i] < 0) {
            cli[i] = c;
            return 0;
        }
    close(c);
    return 0;
}

int main(void) {
    if (sd_listen_fds(1) != 1) {
        fprintf(stderr, "catkeys: expected one socket from systemd\n");
        return 1;
    }
    int kbd = find_kbd();
    if (kbd < 0) {
        fprintf(stderr, "catkeys: no \"%s\" readable\n", NAME);
        return 1;
    }
    sd_event_default(&ev);
    sd_event_add_io(ev, NULL, SD_LISTEN_FDS_START, EPOLLIN, on_accept, NULL);
    sd_event_add_io(ev, NULL, kbd, EPOLLIN, on_input, NULL);
    sd_event_add_time(ev, &flush, CLOCK_MONOTONIC, 0, 5000, on_flush, NULL);
    sd_event_source_set_enabled(flush, SD_EVENT_OFF);
    return sd_event_loop(ev);
}
