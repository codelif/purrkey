#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <libwebsockets.h>
#include <math.h>
#include <stddef.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#include "osu_map.h"
#include "purrkeyd.h"
#include "../proto.h"

#define TOSU_PORT 24050
#define SCAN_US 2000000
#define LOOKAHEAD_MS 1500
#define MISS_GRACE_MS 120
#define STALE_MS 400
// tosu says play while lazer's loader still runs the song select preview, real play starts with a rewind
#define LOADER_REWIND_MS 500
#define LOADER_GIVEUP_MS 10000
#define PATH_STRIDE 2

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
    int mode, play_mode, combo, h300, h100, h50, h0, sb, scene;
    bool paused, failed, kiai, brk, hr, ez, in_play, loading;
    double live, rate, live_at, load_at;
    float cs, ar, od;
    size_t errs;
} o;

static omap_t map;
static bool map_ok;
static uint8_t *judged;
static uint16_t gen;
static int sent, pending;
static float w300, w100, w50;

static void send_map(void);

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
        tab_close();
        if (o.scene != OS_OFF) {
            o.scene = OS_OFF;
            *o.state = 0;
            send_map();
        }
        return;
    }
    tab_open();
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

static const char *osu_files(void) {
    static char p[480];
    snprintf(p, sizeof p, "%s/.local/share/osu/files", getenv("HOME") ? getenv("HOME") : "");
    return p;
}

static bool playing(void) { return o.scene == OS_PLAY && map_ok && o.play_mode == 0; }

static int scene_of(const char *st) {
    if (!osu_pid)
        return OS_OFF;
    if (!strcmp(st, "play"))
        return OS_PLAY;
    if (!strcmp(st, "resultScreen"))
        return OS_RESULT;
    if (!strncmp(st, "select", 6))
        return OS_SELECT;
    return OS_MENU;
}

static double live_now(void) {
    if (o.paused || o.live_at <= 0)
        return o.live;
    return o.live + (now_ms() - o.live_at) * o.rate;
}

static void send_evt(int type, int idx, int val) {
    cat_osu_evt_t e = {gen, type, idx, val};
    board_send(P_OSU_EVT, &e, sizeof e);
    if (trace)
        fprintf(trace, "J %.3f %d %d %d\n", now_ms(), type, idx, val);
}

static void send_map(void) {
    cat_osu_map_t m = {.gen = gen, .scene = o.scene};
    if (map_ok) {
        m.pal_n = map.pal_n;
        memcpy(m.pal, map.pal, sizeof m.pal);
        m.radius = map.radius * 16;
        m.preempt = map.preempt, m.fadein = map.fadein;
        m.w300 = w300, m.w100 = w100, m.w50 = w50;
    }
    board_send(P_OSU_MAP, &m, sizeof m);
}

static int16_t fx(float v) {
    float q = v * OSU_FX;
    return q < -32767 ? -32767 : q > 32767 ? 32767 : (int16_t)lroundf(q);
}

static void send_path(int i) {
    hobj_t *h = &map.o[i];
    int n = (h->npts + PATH_STRIDE - 1) / PATH_STRIDE;
    for (int off = 0; off < n; off += OSU_PTS) {
        cat_osu_path_t p = {gen, i, off, 0, {{0}}};
        for (; p.n < OSU_PTS && off + p.n < n; p.n++) {
            int k = (off + p.n) * PATH_STRIDE;
            if (k >= h->npts || off + p.n == n - 1)
                k = h->npts - 1;
            p.p[p.n][0] = fx(h->pts[k].x), p.p[p.n][1] = fx(h->pts[k].y);
        }
        board_send(P_OSU_PATH, &p, offsetof(cat_osu_path_t, p) + p.n * sizeof p.p[0]);
    }
}

// the board only holds what's about to show, so objects go out a little ahead of the song
static void stream(void) {
    if (!playing())
        return;
    double now = live_now();
    while (sent < map.n && map.o[sent].t - map.preempt <= now + LOOKAHEAD_MS) {
        cat_osu_objs_t b = {gen, 0, {{0}}};
        int first = sent;
        while (b.n < OSU_OBJS && sent < map.n && map.o[sent].t - map.preempt <= now + LOOKAHEAD_MS) {
            hobj_t *h = &map.o[sent];
            b.o[b.n++] = (cat_osu_obj_t){sent,  h->kind,     h->col,     h->spans, h->t, h->end, fx(h->x), fx(h->y),
                                         fx(h->ex), fx(h->ey), h->kind == HO_SLIDER ? (h->npts + PATH_STRIDE - 1) / PATH_STRIDE : 0};
            sent++;
        }
        board_send(P_OSU_OBJ, &b, offsetof(cat_osu_objs_t, o) + b.n * sizeof b.o[0]);
        for (int i = first; i < sent; i++)
            if (map.o[i].kind == HO_SLIDER)
                send_path(i);
    }
}

static void restart_from(double t) {
    gen++;
    sent = 0;
    while (sent < map.n && map.o[sent].end + 200 < t)
        sent++;
    pending = sent;
    if (judged)
        memset(judged, 0, map.n);
    for (int i = 0; i < sent && judged; i++)
        judged[i] = 1;
    send_map();
    stream();
}

static void load_map(void) {
    omap_free(&map);
    free(judged);
    judged = NULL;
    map_ok = false;
    if (!*o.file || !strcmp(o.file, ".")) {
        restart_from(0);
        return;
    }
    char path[1024], ini[512];
    snprintf(path, sizeof path, "%s/%s", osu_files(), o.file);
    snprintf(ini, sizeof ini, "%s/../game.ini", osu_files());
    if (omap_load(&map, path, o.hr, o.ez)) {
        say("osu: can't parse %s", path);
        omap_free(&map);
        restart_from(0);
        return;
    }
    if (o.cs > 0)
        map.cs = o.cs, map.radius = 54.4f - 4.48f * o.cs;
    if (o.ar > 0) {
        map.ar = o.ar;
        map.preempt = o.ar < 5 ? 1200 + 600 * (5 - o.ar) / 5 : 1200 - 750 * (o.ar - 5) / 5;
        map.fadein = 400 * fminf(1, map.preempt / 450);
    }
    float od = o.od > 0 ? o.od : map.od;
    w300 = 80 - 6 * od, w100 = 140 - 8 * od, w50 = 200 - 10 * od;
    if (!omap_colours(&map, ini) && verbose)
        say("osu: unknown skin, using legacy combo colours");
    judged = calloc(map.n, 1);
    map_ok = judged != NULL;
    if (verbose)
        say("osu: loaded %d objects, radius %.1f preempt %.0f", map.n, map.radius, map.preempt);
    restart_from(live_now());
}

static void send_clock(void) {
    cat_osu_clock_t c = {gen, o.scene, 0, (int32_t)live_now(), 0, o.rate, 0, o.combo};
    c.flags = (o.paused ? OF_PAUSED : 0) | (o.kiai ? OF_KIAI : 0) | (o.brk ? OF_BREAK : 0) | (playing() ? OF_STD : 0);
    for (int i = 0; map_ok && i < map.nbeats; i++)
        if (map.beats[i].t <= c.ms || !i)
            c.beat_t0 = map.beats[i].t, c.beat_ms = map.beats[i].beat;
    board_send(P_OSU_CLOCK, &c, sizeof c);
}

static void judge(int i, int type) {
    judged[i] = 1;
    send_evt(type, i, o.combo);
    while (pending < map.n && (judged[pending] || map.o[pending].kind == HO_SPINNER))
        pending++;
}

// lazer counts a miss the moment the late window closes, so the oldest object past it is the one that went
static void count_miss(double now) {
    for (int i = pending; i < sent; i++) {
        hobj_t *h = &map.o[i];
        if (h->t + w50 > now + 30)
            break;
        if (!judged[i] && h->kind != HO_SPINNER) {
            judge(i, OE_MISS);
            return;
        }
    }
    int at = -1;
    for (int i = pending - 1; i >= 0 && i >= pending - 8; i--)
        if (map.o[i].kind == HO_SLIDER && map.o[i].end >= now - 300)
            at = i;
    send_evt(OE_BREAK, at < 0 ? (pending < map.n ? pending : map.n - 1) : at, o.combo);
}

// slider heads that miss don't always bump a count, so stale ones get dropped quietly
static void drop_stale(double now) {
    while (pending < sent && map.o[pending].t + w50 + STALE_MS < now) {
        judged[pending] = 1;
        while (pending < map.n && (judged[pending] || map.o[pending].kind == HO_SPINNER))
            pending++;
    }
}

void osu_resync(void) {
    if (o.scene != OS_OFF)
        restart_from(live_now());
    else
        send_map();
}

static void on_main(json_object *r) {
    json_object *state = jo(r, "state"), *bm = jo(r, "beatmap"), *play = jo(r, "play"), *game = jo(r, "game");
    const char *sn = js(state, "name");
    bool rescene = false;
    if (sn && strcmp(sn, o.state)) {
        say("osu: state %s -> %s", *o.state ? o.state : "-", sn);
        snprintf(o.state, sizeof o.state, "%s", sn);
        results_logged = false;
    }
    o.play_mode = ji(jo(play, "mode"), "number");
    json_object *rs = jo(r, "resultsScreen");
    const char *rk = js(rs, "rank");
    if (!results_logged && !strcmp(o.state, "resultScreen") && rk && *rk) {
        say("osu: results rank %s acc %.2f max combo %d", rk, jd(rs, "accuracy"), ji(rs, "maxCombo"));
        results_logged = true;
        send_evt(OE_PASS, 0, (uint8_t)rk[0] | (rk[1] ? (uint8_t)rk[1] << 8 : 0));
    }
    json_object *mods = jo(play, "mods"), *ma = jo(mods, "array");
    bool hr = false, ez = false;
    for (size_t i = 0; ma && i < json_object_array_length(ma); i++) {
        const char *ac = js(json_object_array_get_idx(ma, i), "acronym");
        hr |= ac && !strcmp(ac, "HR"), ez |= ac && !strcmp(ac, "EZ");
    }
    double rate = jd(mods, "rate");
    o.rate = rate > 0 ? rate : 1;
    json_object *stats = jo(bm, "stats");
    float cs = jd(jo(stats, "cs"), "converted"), ar = jd(jo(stats, "ar"), "converted"), od = jd(jo(stats, "od"), "converted");
    const char *file = js(jo(r, "directPath"), "beatmapFile");
    bool reload = hr != o.hr || ez != o.ez || cs != o.cs || ar != o.ar || od != o.od;
    if (file && strcmp(file, o.file)) {
        snprintf(o.file, sizeof o.file, "%s", file);
        say("osu: beatmap %s mode %d ar %.1f cs %.1f od %.1f", file, ji(jo(bm, "mode"), "number"), ar, cs, od);
        reload = true;
    }
    o.hr = hr, o.ez = ez, o.cs = cs, o.ar = ar, o.od = od;
    bool paused = jb(game, "paused"), failed = jb(play, "failed");
    bool kiai = jb(bm, "isKiai"), brk = jb(bm, "isBreak");
    if (paused != o.paused)
        say("osu: %s", paused ? "paused" : "resumed");
    if (failed && !o.failed) {
        say("osu: failed");
        send_evt(OE_FAIL, 0, o.combo);
    }
    if (kiai != o.kiai && verbose)
        say("osu: kiai %s", kiai ? "on" : "off");
    if (brk != o.brk && verbose)
        say("osu: break %s", brk ? "on" : "off");
    o.paused = paused, o.failed = failed, o.kiai = kiai, o.brk = brk;
    double prev = live_now(), live = jd(jo(bm, "time"), "live");
    o.live = live, o.live_at = now_ms();
    int sc = scene_of(o.state);
    if (sc != OS_PLAY)
        o.in_play = o.loading = false;
    else if (!o.in_play)
        o.in_play = o.loading = true, o.load_at = now_ms();
    else if (o.loading && (live < prev - LOADER_REWIND_MS || now_ms() - o.load_at > LOADER_GIVEUP_MS))
        o.loading = false;
    if (o.loading)
        sc = OS_SELECT;
    if (sc != o.scene)
        o.scene = sc, rescene = true;
    json_object *h = jo(play, "hits");
    int h0 = ji(h, "0"), h50 = ji(h, "50"), h100 = ji(h, "100"), h300 = ji(h, "300"), sb = ji(h, "sliderBreaks");
    int combo = ji(jo(play, "combo"), "current");
    bool restarted = o.scene == OS_PLAY && (h0 + h50 + h100 + h300 < o.h0 + o.h50 + o.h100 + o.h300 || live < prev - 1000);
    if (reload)
        load_map();
    else if (rescene || restarted) {
        if (restarted && !rescene)
            send_evt(OE_RETRY, 0, 0);
        restart_from(live);
    }
    if (playing() && !restarted) {
        double now = live_now();
        for (int k = o.h0; k < h0; k++)
            count_miss(now);
        for (int k = o.sb; k < sb; k++)
            send_evt(OE_BREAK, pending < map.n ? pending : map.n - 1, o.combo);
        drop_stale(now);
    }
    if (verbose && (h0 != o.h0 || sb != o.sb))
        say("osu: miss/break (misses %d, slider breaks %d, combo was %d)", h0, sb, o.combo);
    o.h0 = h0, o.h50 = h50, o.h100 = h100, o.h300 = h300, o.sb = sb, o.combo = combo;
    send_clock();
    stream();
    if (trace)
        fprintf(trace, "M %.3f %s %.0f %d %d %d %d %d %d %d %d\n", now_ms(), o.state, o.live, paused, failed, h300, h100,
                h50, h0, sb, combo);
}

static void on_hit_error(int err) {
    if (!playing())
        return;
    double now = live_now();
    int best = -1;
    double bd = 1e9;
    for (int i = pending; i < sent; i++) {
        hobj_t *h = &map.o[i];
        if (h->t - w50 - MISS_GRACE_MS > now)
            break;
        if (judged[i] || h->kind == HO_SPINNER)
            continue;
        double d = fabs(h->t + err - now);
        if (d < bd)
            bd = d, best = i;
    }
    if (best < 0)
        return;
    int a = abs(err);
    judge(best, a <= w300 ? OE_300 : a <= w100 ? OE_100 : OE_50);
}

static void on_precise(json_object *r) {
    json_object *a = jo(r, "hitErrors");
    if (!a || !json_object_is_type(a, json_type_array))
        return;
    size_t n = json_object_array_length(a);
    if (n < o.errs)
        o.errs = 0;
    for (size_t i = o.errs; i < n; i++) {
        int e = json_object_get_int(json_object_array_get_idx(a, i));
        if (trace)
            fprintf(trace, "E %.3f %zu %d\n", now_ms(), i, e);
        on_hit_error(e);
    }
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

static struct {
    lsrc_t *tick;
    double t0;
    int next, n;
} demo;

static void demo_cursor(double t) {
    int i = 0;
    while (i < map.n && map.o[i].end < t)
        i++;
    float x = 256, y = 192;
    if (i < map.n) {
        hobj_t *h = &map.o[i];
        if (t >= h->t && h->kind == HO_SLIDER && h->npts > 1) {
            double p = (t - h->t) / fmax(1, h->end - h->t) * h->spans;
            int sp = (int)p;
            double fr = p - sp;
            if (sp & 1)
                fr = 1 - fr;
            int k = fr * (h->npts - 1);
            x = h->x + h->pts[k].x, y = h->y + h->pts[k].y;
        } else if (i > 0 && t < h->t) {
            hobj_t *g = &map.o[i - 1];
            double f = (t - g->end) / fmax(1, h->t - g->end);
            f = f < 0 ? 0 : f > 1 ? 1 : f;
            f = f * f * (3 - 2 * f);
            x = g->ex + (h->x - g->ex) * f, y = g->ey + (h->y - g->ey) * f;
        } else {
            x = h->x, y = h->y;
        }
    }
    double w = 16, hh = 9, pw = 0.8 * hh * 4 / 3 / w, ph = 0.8;
    float u = (x - 256) / 512 * pw + 0.5, v = (y + 8 - 192) / 384 * ph + 0.5;
    cat_osu_cur_t c = {fx(x), fx(y), (uint16_t)(u * 65535), (uint16_t)(v * 65535), OC_NEAR | OC_FOCUS};
    board_send(P_OSU_CUR, &c, sizeof c);
}

// autoplays a map at the board without osu, for checking the renderer
static void on_demo(lsrc_t *s, void *u) {
    loop_timer_set(s, loop_now() + 4000);
    double t = now_ms() - demo.t0;
    o.live = t, o.live_at = now_ms();
    if (map_ok && t > map.o[map.n - 1].end + 2000) {
        demo.t0 = now_ms() - (map.o[0].t - 2000);
        restart_from(map.o[0].t - 2000);
        demo.next = 0;
        return;
    }
    while (map_ok && demo.next < map.n && map.o[demo.next].t <= t) {
        if (map.o[demo.next].kind != HO_SPINNER) {
            int r = demo.next % 23 == 7 ? OE_MISS : demo.next % 11 == 3 ? OE_100 : demo.next % 17 == 5 ? OE_50 : OE_300;
            judge(demo.next, r);
        }
        demo.next++;
    }
    if (++demo.n % 25 == 0) {
        send_clock();
        stream();
    }
    demo_cursor(t);
}

static int demo_start(const char *path) {
    snprintf(o.file, sizeof o.file, "%s", path);
    osu_pid = 1;
    o.scene = OS_PLAY, o.play_mode = 0, o.rate = 1;
    char ini[512];
    snprintf(ini, sizeof ini, "%s/../game.ini", osu_files());
    if (omap_load(&map, path, false, false))
        return -EINVAL;
    float od = map.od;
    w300 = 80 - 6 * od, w100 = 140 - 8 * od, w50 = 200 - 10 * od;
    omap_colours(&map, ini);
    judged = calloc(map.n, 1);
    map_ok = judged != NULL;
    demo.t0 = now_ms() - (map.o[0].t - 2000);
    o.live = map.o[0].t - 2000, o.live_at = now_ms();
    restart_from(o.live);
    demo.tick = loop_timer(loop_now(), on_demo, NULL);
    say("osu: demo of %s, %d objects", path, map.n);
    return 0;
}

static void on_exit_stop(void) { tosu_stop(); }

int osu_init(void) {
    const char *dp = getenv("PURRKEY_OSU_DEMO");
    if (dp && *dp)
        return demo_start(dp);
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

// lazer's osu playfield: 0.8 of the window fit to 4:3, centred, nudged down 8 osu px
void osu_pen(float u, float v, bool near) {
    double w, h;
    bool focus = hypr_osu(&w, &h);
    if (!(w > 0 && h > 0))
        w = 16, h = 9;
    if (!focus && !playing())
        return;
    double pw = w * 3 / 4 >= h ? 0.8 * h * 4 / 3 / w : 0.8, ph = w * 3 / 4 >= h ? 0.8 : 0.8 * w * 3 / 4 / h;
    float x = (u - 0.5) / pw * 512 + 256, y = (v - 0.5) / ph * 384 + 192 - 8;
    cat_osu_cur_t c = {fx(x), fx(y), (uint16_t)(u * 65535 + 0.5f), (uint16_t)(v * 65535 + 0.5f),
                       (near ? OC_NEAR : 0) | (focus ? OC_FOCUS : 0)};
    board_send(P_OSU_CUR, &c, sizeof c);
    if (trace && near)
        fprintf(trace, "P %.3f %.4f %.4f %.1f %.1f\n", now_ms(), u, v, x, y);
}
