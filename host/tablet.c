#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

#include "purrkeyd.h"

// opentabletdriver's digitizer specs, the vendor interface reports these after the init report lazer sends
static const struct {
    unsigned vid, pid, max_x, max_y;
} known[] = {
    {0x28bd, 0x0948, 35595, 22219},
};

static int fd = -1, dev = -1, ino = -1;
static lsrc_t *src, *ino_src;
static char dev_name[256];
static struct {
    float w, h, ox, oy, sx, sy, rot, oox, ooy, osx, osy;
    bool ok;
} a;

static const char *osu_dir(void) {
    static char p[480];
    snprintf(p, sizeof p, "%s/.local/share/osu", getenv("HOME") ? getenv("HOME") : "");
    return p;
}

static const char *input_json(void) {
    static char p[512];
    snprintf(p, sizeof p, "%s/input.json", osu_dir());
    return p;
}

static json_object *jo(json_object *o, const char *k) {
    json_object *v;
    return o && json_object_object_get_ex(o, k, &v) ? v : NULL;
}

static bool vec(json_object *o, const char *k, float *x, float *y) {
    json_object *v = jo(o, k);
    if (!v)
        return false;
    *x = json_object_get_double(jo(v, "x")), *y = json_object_get_double(jo(v, "y"));
    return true;
}

static void tab_reload(void) {
    json_object *r = json_object_from_file(input_json()), *hs = jo(r, "InputHandlers"), *t = NULL;
    for (size_t i = 0; hs && i < json_object_array_length(hs); i++) {
        json_object *h = json_object_array_get_idx(hs, i);
        const char *ty = json_object_get_string(jo(h, "$type"));
        if (ty && strstr(ty, "OpenTabletDriverHandler"))
            t = h;
    }
    a.ok = t && json_object_get_boolean(jo(t, "Enabled"));
    if (a.ok) {
        vec(jo(t, "Tablet"), "Size", &a.w, &a.h);
        if (!vec(t, "AreaSize", &a.sx, &a.sy) || !a.sx)
            a.sx = a.w, a.sy = a.h;
        if (!vec(t, "AreaOffset", &a.ox, &a.oy) || (!a.ox && !a.oy))
            a.ox = a.w / 2, a.oy = a.h / 2;
        if (!vec(t, "OutputAreaOffset", &a.oox, &a.ooy))
            a.oox = a.ooy = 0.5f;
        if (!vec(t, "OutputAreaSize", &a.osx, &a.osy))
            a.osx = a.osy = 1;
        a.rot = json_object_get_double(jo(t, "Rotation"));
        a.ok = a.w > 0 && a.h > 0;
    }
    json_object_put(r);
    say("osu: tablet area %s", a.ok ? "loaded" : "missing, lazer's tablet handler is off");
    if (a.ok && verbose)
        say("osu: tablet %gx%g mm, area %gx%g at %g,%g rot %g, output %gx%g at %g,%g", a.w, a.h, a.sx, a.sy, a.ox, a.oy,
            a.rot, a.osx, a.osy, a.oox, a.ooy);
}

// mirrors otd's absolute mode: tablet mm around the area centre, rotated, scaled onto the output rect, clipped
static void report(const uint8_t *r, ssize_t n) {
    if (n < 12 || r[0] != 2 || !a.ok)
        return;
    if (r[1] == 0xc0) {
        osu_pen(0, 0, false);
        return;
    }
    if ((r[1] & 0x10) || r[1] == 0xb4 || r[1] == 0xf2 || r[1] == 0xf8)
        return;
    unsigned x = r[2] | r[3] << 8 | r[10] << 16, y = r[4] | r[5] << 8 | r[11] << 16;
    float mx = (float)x / known[dev].max_x * a.w - a.ox, my = (float)y / known[dev].max_y * a.h - a.oy;
    float c = cosf(-a.rot * (float)M_PI / 180), s = sinf(-a.rot * (float)M_PI / 180);
    float rx = mx * c - my * s, ry = mx * s + my * c;
    float u = rx / a.sx * a.osx + (a.oox - 0.5f) * (1 - a.osx) + 0.5f;
    float v = ry / a.sy * a.osy + (a.ooy - 0.5f) * (1 - a.osy) + 0.5f;
    osu_pen(u < 0 ? 0 : u > 1 ? 1 : u, v < 0 ? 0 : v > 1 ? 1 : v, true);
}

static void on_read(lsrc_t *s, int f, int ev, void *u) {
    uint8_t b[64];
    ssize_t n;
    while ((n = read(f, b, sizeof b)) > 0)
        report(b, n);
    if (n < 0 && errno == EAGAIN)
        return;
    say("osu: tablet %s gone", dev_name);
    tab_close();
}

// lazer rewrites input.json on every tablet setting change, so the area follows edits mid session
static void on_ino(lsrc_t *s, int f, int ev, void *u) {
    char b[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
    bool hit = false;
    ssize_t n;
    while ((n = read(f, b, sizeof b)) > 0)
        for (char *p = b; p < b + n; p += sizeof(struct inotify_event) + ((struct inotify_event *)p)->len) {
            struct inotify_event *e = (void *)p;
            hit |= e->len && !strcmp(e->name, "input.json");
        }
    if (hit)
        tab_reload();
}

static void watch(void) {
    if (ino >= 0)
        return;
    ino = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (ino < 0 || inotify_add_watch(ino, osu_dir(), IN_CLOSE_WRITE | IN_MOVED_TO) < 0) {
        say("osu: can't watch %s: %s", osu_dir(), strerror(errno));
        if (ino >= 0)
            close(ino);
        ino = -1;
        return;
    }
    ino_src = loop_io(ino, L_IN, on_ino, NULL);
}

static bool vendor_iface(const char *name) {
    char p[300];
    uint8_t d[4];
    snprintf(p, sizeof p, "/sys/class/hidraw/%s/device/report_descriptor", name);
    int f = open(p, O_RDONLY | O_CLOEXEC);
    if (f < 0)
        return false;
    ssize_t n = read(f, d, sizeof d);
    close(f);
    return n >= 3 && d[0] == 0x06 && d[1] == 0x0a && d[2] == 0xff;
}

static int match(const char *name) {
    char p[300], line[128];
    snprintf(p, sizeof p, "/sys/class/hidraw/%s/device/uevent", name);
    FILE *f = fopen(p, "r");
    if (!f)
        return -1;
    int hit = -1;
    unsigned bus, vid, pid;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "HID_ID=%x:%x:%x", &bus, &vid, &pid) == 3)
            for (size_t i = 0; i < sizeof known / sizeof *known; i++)
                if (known[i].vid == vid && known[i].pid == pid)
                    hit = i;
    fclose(f);
    return hit >= 0 && vendor_iface(name) ? hit : -1;
}

int tab_open(void) {
    if (fd >= 0)
        return 0;
    watch();
    tab_reload();
    DIR *d = opendir("/sys/class/hidraw");
    if (!d)
        return -errno;
    int err = -ENODEV;
    for (struct dirent *e; fd < 0 && (e = readdir(d));) {
        if (strncmp(e->d_name, "hidraw", 6))
            continue;
        int k = match(e->d_name);
        if (k < 0)
            continue;
        char p[300];
        snprintf(p, sizeof p, "/dev/%s", e->d_name);
        fd = open(p, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            err = -errno;
            say("osu: tablet %s: %s", p, strerror(errno));
            continue;
        }
        dev = k;
        snprintf(dev_name, sizeof dev_name, "%s", e->d_name);
    }
    closedir(d);
    if (fd < 0)
        return err;
    src = loop_io(fd, L_IN, on_read, NULL);
    say("osu: reading tablet on %s", dev_name);
    return 0;
}

void tab_close(void) {
    if (fd < 0)
        return;
    loop_free(src);
    close(fd);
    fd = -1, src = NULL;
    if (ino >= 0) {
        loop_free(ino_src);
        close(ino);
        ino = -1, ino_src = NULL;
    }
    osu_pen(0, 0, false);
}
