#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "purrkeyd.h"

static char dir[96];
static int ev_fd = -1;
static char line[512];
static size_t line_n;
static double box[4] = {0, 0, 1, 1};
static int last_x = -1, last_y = -1;
static double mon_cx[16];
static int cur_mon = -1;

static int hconnect(const char *sock) {
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    snprintf(a.sun_path, sizeof a.sun_path, "%s/%s", dir, sock);
    struct timeval tv = {0, 100000};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    if (connect(s, (void *)&a, sizeof a) < 0) {
        int e = errno;
        close(s);
        return -e;
    }
    return s;
}

static ssize_t request(const char *cmd, char *out, size_t n) {
    int s = hconnect(".socket.sock");
    if (s < 0)
        return s;
    size_t got = 0;
    ssize_t r;
    if (write(s, cmd, strlen(cmd)) < 0) {
        close(s);
        return -errno;
    }
    while (got < n - 1 && (r = read(s, out + got, n - 1 - got)) > 0)
        got += r;
    close(s);
    out[got] = 0;
    return got;
}

static double num_after(const char *s, const char *key) {
    const char *p = strstr(s, key);
    return p ? strtod(p + strlen(key), NULL) : 0;
}

static void monitors(void) {
    static char buf[16384];
    if (request("j/monitors", buf, sizeof buf) <= 0)
        return;
    double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
    for (char *m = strstr(buf, "\"id\":"); m; m = strstr(m + 1, "\n    \"id\":")) {
        char *end = strstr(m + 1, "\n    \"id\":");
        char save = 0;
        if (end)
            save = *end, *end = 0;
        double w = num_after(m, "\"width\":"), h = num_after(m, "\"height\":"), x = num_after(m, "\"x\":"),
               y = num_after(m, "\"y\":"), sc = num_after(m, "\"scale\":");
        int tr = num_after(m, "\"transform\":"), id = num_after(m, "\"id\":");
        if (sc <= 0)
            sc = 1;
        double lw = (tr & 1 ? h : w) / sc, lh = (tr & 1 ? w : h) / sc;
        if (id >= 0 && id < 16)
            mon_cx[id] = x + lw / 2;
        if (x < x0)
            x0 = x;
        if (y < y0)
            y0 = y;
        if (x + lw > x1)
            x1 = x + lw;
        if (y + lh > y1)
            y1 = y + lh;
        if (end)
            *end = save;
    }
    if (x1 > x0 && y1 > y0) {
        box[0] = x0, box[1] = y0, box[2] = x1 - x0, box[3] = y1 - y0;
        if (verbose)
            say("hyprland: desktop %gx%g at %g,%g", box[2], box[3], box[0], box[1]);
    }
}

// a jump to another monitor looks toward that monitor, otherwise workspace order decides
static void set_ws(int id, int mon) {
    if (!(st.have & H_WORKSPACE) || id != st.workspace) {
        double d = mon >= 0 && mon < 16 && cur_mon >= 0 && cur_mon < 16 && mon != cur_mon ? mon_cx[mon] - mon_cx[cur_mon] : 0;
        st.ws_dir = d > 0 ? 1 : d < 0 ? -1 : 0;
        st.workspace = id;
        st.have |= H_WORKSPACE;
        st_dirty(true);
    }
    cur_mon = mon;
}

static void active(void) {
    char buf[2048];
    if (request("j/activeworkspace", buf, sizeof buf) > 0 && strstr(buf, "\"monitorID\":"))
        set_ws(num_after(buf, "\"id\":"), num_after(buf, "\"monitorID\":"));
}

static void event(char *l) {
    char *arg = strstr(l, ">>");
    if (!arg)
        return;
    *arg = 0;
    arg += 2;
    if (!strcmp(l, "workspacev2") || !strcmp(l, "focusedmonv2"))
        active();
    else if (!strcmp(l, "monitoraddedv2") || !strcmp(l, "monitorremovedv2") || !strcmp(l, "configreloaded"))
        monitors();
}

static void on_event(lsrc_t *s, int fd, int re, void *u) {
    char buf[1024];
    ssize_t n = read(fd, buf, sizeof buf);
    if (n <= 0) {
        if (n < 0 && errno == EAGAIN)
            return;
        say("hyprland: event socket closed");
        loop_free(s);
        close(fd);
        st.have &= ~(H_WORKSPACE | H_CURSOR);
        return;
    }
    for (ssize_t i = 0; i < n; i++) {
        if (buf[i] != '\n') {
            if (line_n < sizeof line - 1)
                line[line_n++] = buf[i];
            continue;
        }
        line[line_n] = 0;
        event(line);
        line_n = 0;
    }
}

static void on_cursor(lsrc_t *s, void *u) {
    loop_timer_set(s, loop_now() + 50000);
    if (st.idle || st.suspend)
        return;
    char buf[64];
    if (request("cursorpos", buf, sizeof buf) <= 0)
        return;
    int x, y;
    if (sscanf(buf, "%d, %d", &x, &y) != 2 || (x == last_x && y == last_y))
        return;
    last_x = x, last_y = y;
    double fx = (x - box[0]) / box[2], fy = (y - box[1]) / box[3];
    fx = fx < 0 ? 0 : fx > 1 ? 1 : fx;
    fy = fy < 0 ? 0 : fy > 1 ? 1 : fy;
    st.cur_x = fx * 65535 + 0.5;
    st.cur_y = fy * 65535 + 0.5;
    st.have |= H_CURSOR;
    st_dirty(false);
}

int hypr_init(void) {
    const char *rt = getenv("XDG_RUNTIME_DIR"), *sig = getenv("HYPRLAND_INSTANCE_SIGNATURE");
    if (!rt || !sig)
        return -ENOENT;
    snprintf(dir, sizeof dir, "%s/hypr/%s", rt, sig);
    monitors();
    active();
    ev_fd = hconnect(".socket2.sock");
    if (ev_fd < 0)
        return ev_fd;
    struct timeval tv = {0, 0};
    setsockopt(ev_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    loop_io(ev_fd, L_IN, on_event, NULL);
    loop_timer(loop_now() + 50000, on_cursor, NULL);
    return 0;
}
