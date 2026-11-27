#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <libwebsockets.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#include "purrkeyd.h"

#define TOSU_PORT 24050
#define SCAN_US 2000000

extern char **environ;

enum { EP_MAIN, EP_PRECISE };

typedef struct {
    const char *path, *filter;
    struct lws *wsi;
    bool up, want_filter;
    char *buf;
    size_t n, cap;
} ep_t;

static const char main_filter[] =
    "applyFilters:[\"state\",\"game\","
    "{\"field\":\"beatmap\",\"keys\":[\"isKiai\",\"isBreak\",\"checksum\",\"mode\","
    "{\"field\":\"time\",\"keys\":[\"live\",\"firstObject\",\"lastObject\"]},"
    "{\"field\":\"stats\",\"keys\":[\"ar\",\"cs\",\"od\",\"hitWindow\",{\"field\":\"bpm\",\"keys\":[\"realtime\"]}]}]},"
    "{\"field\":\"play\",\"keys\":[\"failed\",\"mode\",\"hits\",\"combo\",\"healthBar\",\"rank\",\"mods\",\"accuracy\"]},"
    "{\"field\":\"directPath\",\"keys\":[\"beatmapFile\"]},"
    "{\"field\":\"resultsScreen\",\"keys\":[\"rank\",\"accuracy\",\"maxCombo\",\"hits\"]}]";
static const char precise_filter[] = "applyFilters:[\"hitErrors\"]";

static ep_t eps[2] = {
    {.path = "/websocket/v2", .filter = main_filter},
    {.path = "/websocket/v2/precise", .filter = precise_filter},
};

static struct lws_context *ctx;
static lsrc_t *scan_src, *svc_src, *recon_src;
static bool results_logged;
static pid_t osu_pid, tosu_pid;
static uint64_t tosu_since, ws_since;
static bool warned_grant;
static FILE *trace;

static struct {
    char state[32], file[512], checksum[40], rank[4];
    int mode, play_mode, combo, h300, h100, h50, h0, sb;
    bool paused, failed, kiai, brk;
    double live;
    size_t errs;
} o;

static const char *tosu_dir(void) {
    static char p[512];
    snprintf(p, sizeof p, "%s/.local/share/tosu", getenv("HOME") ? getenv("HOME") : "");
    return p;
}

static pid_t find_osu(void) {
    DIR *d = opendir("/proc");
    if (!d)
        return 0;
    pid_t found = 0;
    uid_t me = getuid();
    for (struct dirent *e; !found && (e = readdir(d));) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9')
            continue;
        char p[300], comm[32] = "";
        snprintf(p, sizeof p, "/proc/%s/comm", e->d_name);
        FILE *f = fopen(p, "r");
        if (!f)
            continue;
        bool hit = fgets(comm, sizeof comm, f) && !strcmp(comm, "osu!\n");
        fclose(f);
        struct stat s;
        snprintf(p, sizeof p, "/proc/%s", e->d_name);
        if (hit && !stat(p, &s) && s.st_uid == me)
            found = atoi(e->d_name);
    }
    closedir(d);
    return found;
}

static bool readable(pid_t p) {
    char path[64], line[128];
    snprintf(path, sizeof path, "/proc/%d/maps", p);
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    unsigned long a = 0;
    if (fgets(line, sizeof line, f))
        a = strtoul(line, NULL, 16);
    fclose(f);
    char b[4];
    struct iovec l = {b, sizeof b}, r = {(void *)a, sizeof b};
    return a && process_vm_readv(p, &l, 1, &r, 1, 0) == sizeof b;
}

static void tosu_start(void) {
    char bin[600], logp[600];
    snprintf(bin, sizeof bin, "%s/tosu", tosu_dir());
    const char *xs = getenv("XDG_STATE_HOME");
    if (xs)
        snprintf(logp, sizeof logp, "%s/purrkey", xs);
    else
        snprintf(logp, sizeof logp, "%s/.local/state/purrkey", getenv("HOME") ? getenv("HOME") : "");
    mkdir(logp, 0700);
    strncat(logp, "/tosu.log", sizeof logp - strlen(logp) - 1);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addchdir_np(&fa, tosu_dir());
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, logp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    char *argv[] = {bin, NULL};
    int r = posix_spawn(&tosu_pid, bin, &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    if (r) {
        tosu_pid = 0;
        say("osu: can't start %s: %s", bin, strerror(r));
        return;
    }
    tosu_since = loop_now();
    say("osu: started tosu (pid %d), log in %s", tosu_pid, logp);
    loop_timer_set(recon_src, loop_now() + 500000);
}

// tosu ignores SIGTERM and SIGINT
static void tosu_stop(void) {
    if (tosu_pid <= 0)
        return;
    kill(tosu_pid, SIGKILL);
    waitpid(tosu_pid, NULL, 0);
    say("osu: stopped tosu");
    tosu_pid = 0;
}

static void connect_ep(ep_t *e) {
    struct lws_client_connect_info ci = {0};
    ci.context = ctx;
    ci.address = "127.0.0.1";
    ci.port = TOSU_PORT;
    ci.path = e->path;
    ci.host = "127.0.0.1";
    ci.origin = "127.0.0.1";
    ci.protocol = NULL;
    ci.opaque_user_data = e;
    ci.pwsi = &e->wsi;
    static const lws_retry_bo_t rb = {.secs_since_valid_ping = 20, .secs_since_valid_hangup = 60};
    ci.retry_and_idle_policy = &rb;
    lws_client_connect_via_info(&ci);
}

static void on_recon(lsrc_t *s, void *u) {
    if (!tosu_pid && !osu_pid)
        return;
    for (int i = 0; i < 2; i++)
        if (!eps[i].wsi)
            connect_ep(&eps[i]);
}

static void on_scan(lsrc_t *s, void *u) {
    loop_timer_set(s, loop_now() + SCAN_US);
    if (tosu_pid > 0 && waitpid(tosu_pid, NULL, WNOHANG) == tosu_pid) {
        say("osu: tosu exited");
        tosu_pid = 0;
    }
    pid_t p = find_osu();
    if (p != osu_pid) {
        if (p)
            say("osu: found osu (pid %d)", p);
        else if (osu_pid)
            say("osu: osu exited");
        osu_pid = p;
        warned_grant = false;
    }
    if (!osu_pid) {
        tosu_stop();
        return;
    }
    if (!readable(osu_pid)) {
        if (!warned_grant) {
            say("osu: can't read osu's memory, start it through purrkey-osu (or the osu-lazer shim)");
            notify_user("osu was started without purrkey-osu, restart it with osu-lazer from rofi for the cat");
        }
        warned_grant = true;
        return;
    }
    if (tosu_pid && !eps[EP_MAIN].up && loop_now() - (ws_since > tosu_since ? ws_since : tosu_since) > 20000000) {
        say("osu: tosu isn't serving, restarting it");
        tosu_stop();
    }
    if (!tosu_pid)
        tosu_start();
}

static const char *js(json_object *o, const char *k) {
    json_object *v;
    return json_object_object_get_ex(o, k, &v) ? json_object_get_string(v) : NULL;
}

static json_object *jo(json_object *o, const char *k) {
    json_object *v;
    return o && json_object_object_get_ex(o, k, &v) ? v : NULL;
}

static double jd(json_object *o, const char *k) { return json_object_get_double(jo(o, k)); }
static int ji(json_object *o, const char *k) { return json_object_get_int(jo(o, k)); }
static bool jb(json_object *o, const char *k) { return json_object_get_boolean(jo(o, k)); }

static double now_ms(void) { return loop_now() / 1000.0; }

static void on_main(json_object *r) {
    json_object *state = jo(r, "state"), *bm = jo(r, "beatmap"), *play = jo(r, "play"), *game = jo(r, "game");
    const char *sn = js(state, "name");
    if (sn && strcmp(sn, o.state)) {
        say("osu: state %s -> %s", *o.state ? o.state : "-", sn);
        snprintf(o.state, sizeof o.state, "%s", sn);
        results_logged = false;
    }
    json_object *rs = jo(r, "resultsScreen");
    const char *rk = js(rs, "rank");
    if (!results_logged && !strcmp(o.state, "resultScreen") && rk && *rk) {
        say("osu: results rank %s acc %.2f max combo %d", rk, jd(rs, "accuracy"), ji(rs, "maxCombo"));
        results_logged = true;
    }
    const char *file = js(jo(r, "directPath"), "beatmapFile");
    if (file && strcmp(file, o.file)) {
        snprintf(o.file, sizeof o.file, "%s", file);
        json_object *stats = jo(bm, "stats");
        say("osu: beatmap %s mode %d ar %.1f cs %.1f od %.1f", file, ji(jo(bm, "mode"), "number"),
            jd(jo(stats, "ar"), "converted"), jd(jo(stats, "cs"), "converted"), jd(jo(stats, "od"), "converted"));
    }
    bool paused = jb(game, "paused"), failed = jb(play, "failed");
    bool kiai = jb(bm, "isKiai"), brk = jb(bm, "isBreak");
    if (paused != o.paused)
        say("osu: %s", paused ? "paused" : "resumed");
    if (failed && !o.failed)
        say("osu: failed");
    if (kiai != o.kiai && verbose)
        say("osu: kiai %s", kiai ? "on" : "off");
    if (brk != o.brk && verbose)
        say("osu: break %s", brk ? "on" : "off");
    o.paused = paused, o.failed = failed, o.kiai = kiai, o.brk = brk;
    json_object *h = jo(play, "hits");
    int h0 = ji(h, "0"), h50 = ji(h, "50"), h100 = ji(h, "100"), h300 = ji(h, "300"), sb = ji(h, "sliderBreaks");
    int combo = ji(jo(play, "combo"), "current");
    if (verbose && (h0 != o.h0 || sb != o.sb))
        say("osu: miss/break (misses %d, slider breaks %d, combo was %d)", h0, sb, o.combo);
    o.h0 = h0, o.h50 = h50, o.h100 = h100, o.h300 = h300, o.sb = sb, o.combo = combo;
    o.live = jd(jo(bm, "time"), "live");
    if (trace)
        fprintf(trace, "M %.3f %s %.0f %d %d %d %d %d %d %d %d\n", now_ms(), o.state, o.live, paused, failed, h300, h100,
                h50, h0, sb, combo);
}

static void on_precise(json_object *r) {
    json_object *a = jo(r, "hitErrors");
    if (!a || !json_object_is_type(a, json_type_array))
        return;
    size_t n = json_object_array_length(a);
    if (n < o.errs)
        o.errs = 0;
    for (size_t i = o.errs; i < n; i++)
        if (trace)
            fprintf(trace, "E %.3f %zu %d\n", now_ms(), i, json_object_get_int(json_object_array_get_idx(a, i)));
    o.errs = n;
}

static void got(ep_t *e) {
    json_tokener *t = json_tokener_new();
    json_object *r = json_tokener_parse_ex(t, e->buf, e->n);
    json_tokener_free(t);
    if (!r)
        return;
    if (e == &eps[EP_MAIN])
        on_main(r);
    else
        on_precise(r);
    json_object_put(r);
}

static lsrc_t *fds[1024];
static short fd_ev[1024];

static void on_fd(lsrc_t *s, int fd, int ev, void *u) {
    struct lws_pollfd p = {.fd = fd, .events = fd_ev[fd], .revents = 0};
    if (ev & L_IN)
        p.revents |= LWS_POLLIN;
    if (ev & L_OUT)
        p.revents |= LWS_POLLOUT;
    if (ev & (L_HUP | L_ERR))
        p.revents |= LWS_POLLHUP;
    lws_service_fd(ctx, &p);
}

static int to_l(int e) { return (e & LWS_POLLIN ? L_IN : 0) | (e & LWS_POLLOUT ? L_OUT : 0); }

static int cb(struct lws *wsi, enum lws_callback_reasons why, void *user, void *in, size_t len) {
    ep_t *e = wsi ? lws_get_opaque_user_data(wsi) : NULL;
    struct lws_pollargs *pa = in;
    switch (why) {
    case LWS_CALLBACK_ADD_POLL_FD:
        if (pa->fd >= 0 && pa->fd < 1024 && !fds[pa->fd])
            fds[pa->fd] = loop_io(pa->fd, to_l(pa->events), on_fd, NULL), fd_ev[pa->fd] = pa->events;
        break;
    case LWS_CALLBACK_DEL_POLL_FD:
        if (pa->fd >= 0 && pa->fd < 1024 && fds[pa->fd]) {
            loop_free(fds[pa->fd]);
            fds[pa->fd] = NULL;
        }
        break;
    case LWS_CALLBACK_CHANGE_MODE_POLL_FD:
        if (pa->fd >= 0 && pa->fd < 1024 && fds[pa->fd])
            loop_io_set(fds[pa->fd], to_l(pa->events)), fd_ev[pa->fd] = pa->events;
        break;
    case LWS_CALLBACK_CLIENT_ESTABLISHED:
        if (!e)
            break;
        e->up = true, e->want_filter = true, e->n = 0;
        say("osu: tosu %s connected", e->path);
        lws_callback_on_writable(wsi);
        break;
    case LWS_CALLBACK_CLIENT_WRITEABLE:
        if (e && e->want_filter) {
            size_t n = strlen(e->filter);
            unsigned char *b = malloc(LWS_PRE + n);
            if (!b)
                break;
            memcpy(b + LWS_PRE, e->filter, n);
            lws_write(wsi, b + LWS_PRE, n, LWS_WRITE_TEXT);
            free(b);
            e->want_filter = false;
        }
        break;
    case LWS_CALLBACK_CLIENT_RECEIVE:
        if (!e)
            break;
        if (lws_is_first_fragment(wsi))
            e->n = 0;
        if (e->n + len + 1 > e->cap) {
            size_t c = (e->n + len + 1) * 2;
            char *nb = realloc(e->buf, c);
            if (!nb)
                return -1;
            e->buf = nb, e->cap = c;
        }
        memcpy(e->buf + e->n, in, len);
        e->n += len;
        if (lws_is_final_fragment(wsi) && !lws_remaining_packet_payload(wsi)) {
            e->buf[e->n] = 0;
            got(e);
            e->n = 0;
        }
        break;
    case LWS_CALLBACK_CLIENT_CONNECTION_ERROR:
    case LWS_CALLBACK_CLIENT_CLOSED:
        if (!e)
            break;
        if (e->up) {
            say("osu: tosu %s disconnected", e->path);
            if (e == &eps[EP_MAIN])
                ws_since = loop_now();
        }
        e->up = false, e->wsi = NULL;
        if (tosu_pid || osu_pid)
            loop_timer_set(recon_src, loop_now() + 1000000);
        break;
    default:
        break;
    }
    return 0;
}

static void on_svc(lsrc_t *s, void *u) {
    lws_service(ctx, -1);
    loop_timer_set(s, loop_now() + 250000);
}

// external poll means we own forced service: lws leaves already-read frames in its buffers otherwise
static void on_prepare(lsrc_t *s, void *u) {
    for (int i = 0; i < 64 && !lws_service_adjust_timeout(ctx, 1, 0); i++)
        lws_service_tsi(ctx, -1, 0);
}

static void lws_say(int level, const char *line) {
    size_t n = strlen(line);
    say("osu: lws: %.*s", (int)(n && line[n - 1] == '\n' ? n - 1 : n), line);
}

static void on_exit_stop(void) { tosu_stop(); }

int osu_init(void) {
    char bin[600];
    snprintf(bin, sizeof bin, "%s/tosu", tosu_dir());
    if (access(bin, X_OK))
        return -ENOENT;
    lws_set_log_level(LLL_ERR, lws_say);
    static const struct lws_protocols protos[] = {{"tosu", cb, 0, 1 << 16, 0, NULL, 0}, LWS_PROTOCOL_LIST_TERM};
    struct lws_context_creation_info ci = {0};
    ci.port = CONTEXT_PORT_NO_LISTEN;
    ci.protocols = protos;
    ctx = lws_create_context(&ci);
    if (!ctx)
        return -ENOMEM;
    const char *tp = getenv("PURRKEY_OSU_TRACE");
    if (tp && *tp) {
        trace = fopen(tp, "w");
        if (trace)
            setvbuf(trace, NULL, _IOLBF, 0);
    }
    atexit(on_exit_stop);
    recon_src = loop_timer(L_NEVER, on_recon, NULL);
    svc_src = loop_timer(loop_now() + 250000, on_svc, NULL);
    loop_prepare(on_prepare, NULL);
    scan_src = loop_timer(loop_now(), on_scan, NULL);
    return 0;
}
