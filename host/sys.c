#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <systemd/sd-device.h>
#include <unistd.h>

#include "catd.h"

#define CAM_DEBOUNCE 1000000

static char temp_path[300];
static int ino = -1;
static struct {
    int wd, opens;
} cams[16];
static sd_event_source *cam_timer;

static long read_long(const char *path) {
    FILE *f = fopen(path, "re");
    long v = -1;
    if (f) {
        if (fscanf(f, "%ld", &v) != 1)
            v = -1;
        fclose(f);
    }
    return v;
}

static void backlight(sd_device *d) {
    const char *b, *m;
    if (sd_device_get_sysattr_value(d, "actual_brightness", &b) < 0 ||
        sd_device_get_sysattr_value(d, "max_brightness", &m) < 0 || atol(m) <= 0)
        return;
    long pct = (atol(b) * 100 + atol(m) / 2) / atol(m);
    if (!(st.have & H_BRIGHT) || pct != st.bright) {
        st.bright = pct;
        st.have |= H_BRIGHT;
        st_dirty(false);
    }
}

static void cam_watch(const char *node);

static int on_udev(sd_device_monitor *m, sd_device *d, void *u) {
    const char *sub, *node;
    sd_device_action_t a;
    if (sd_device_get_subsystem(d, &sub) < 0 || sd_device_get_action(d, &a) < 0)
        return 0;
    if (!strcmp(sub, "backlight") && a == SD_DEVICE_CHANGE) {
        sd_device_set_sysattr_value(d, "actual_brightness", NULL);
        backlight(d);
    } else if (!strcmp(sub, "video4linux") && a == SD_DEVICE_ADD && sd_device_get_devname(d, &node) >= 0)
        cam_watch(node);
    return 0;
}

static int backlight_init(void) {
    sd_device_enumerator *e;
    int r = sd_device_enumerator_new(&e);
    if (r < 0)
        return r;
    sd_device_enumerator_add_match_subsystem(e, "backlight", true);
    sd_device *d = sd_device_enumerator_get_device_first(e);
    if (d)
        backlight(d);
    sd_device_enumerator_unref(e);
    return d ? 0 : -ENODEV;
}

static int on_temp(sd_event_source *s, uint64_t usec, void *u) {
    sd_event_source_set_time(s, usec + 1000000);
    long t = read_long(temp_path);
    if (t < 0)
        return 0;
    t = (t + 500) / 1000;
    t = t < 0 ? 0 : t > 255 ? 255 : t;
    if (!(st.have & H_TEMP) || t != st.temp) {
        st.temp = t;
        st.have |= H_TEMP;
        st_dirty(false);
    }
    return 0;
}

static int temp_init(void) {
    DIR *d = opendir("/sys/class/thermal");
    struct dirent *de;
    char p[300], type[64];
    if (!d)
        return -errno;
    while ((de = readdir(d))) {
        if (strncmp(de->d_name, "thermal_zone", 12))
            continue;
        snprintf(p, sizeof p, "/sys/class/thermal/%s/type", de->d_name);
        FILE *f = fopen(p, "re");
        if (!f)
            continue;
        if (fgets(type, sizeof type, f) && !strncmp(type, "x86_pkg_temp", 12))
            snprintf(temp_path, sizeof temp_path, "/sys/class/thermal/%s/temp", de->d_name);
        fclose(f);
    }
    closedir(d);
    if (!temp_path[0])
        return -ENODEV;
    uint64_t t;
    sd_event_now(ev, CLOCK_MONOTONIC, &t);
    sd_event_source *s;
    sd_event_add_time(ev, &s, CLOCK_MONOTONIC, t, 100000, on_temp, NULL);
    sd_event_source_set_enabled(s, SD_EVENT_ON);
    sd_event_source_set_floating(s, true);
    sd_event_source_unref(s);
    return 0;
}

static bool cam_open(void) {
    for (int i = 0; i < 16; i++)
        if (cams[i].wd > 0 && cams[i].opens > 0)
            return true;
    return false;
}

static void cam_set(uint8_t on) {
    if (on != st.cam) {
        if (verbose)
            say("camera: %s", on ? "on" : "off");
        st.cam = on;
        st_dirty(false);
    }
}

static int on_cam_timer(sd_event_source *s, uint64_t u, void *x) {
    cam_set(cam_open());
    return 0;
}

static int on_ino(sd_event_source *s, int fd, uint32_t re, void *u) {
    char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
    ssize_t n = read(fd, buf, sizeof buf);
    for (char *p = buf; n > 0 && p < buf + n;) {
        struct inotify_event *e = (void *)p;
        for (int i = 0; i < 16; i++)
            if (cams[i].wd == e->wd) {
                if (e->mask & IN_OPEN)
                    cams[i].opens++;
                if (e->mask & (IN_CLOSE_WRITE | IN_CLOSE_NOWRITE) && cams[i].opens > 0)
                    cams[i].opens--;
                if (e->mask & IN_IGNORED)
                    cams[i].wd = 0, cams[i].opens = 0;
            }
        p += sizeof *e + e->len;
    }
    if (!cam_open())
        cam_set(0);
    else if (!st.cam) {
        uint64_t t;
        sd_event_now(ev, CLOCK_MONOTONIC, &t);
        sd_event_source_set_time(cam_timer, t + CAM_DEBOUNCE);
        sd_event_source_set_enabled(cam_timer, SD_EVENT_ONESHOT);
    }
    return 0;
}

static void cam_watch(const char *node) {
    int wd = inotify_add_watch(ino, node, IN_OPEN | IN_CLOSE_WRITE | IN_CLOSE_NOWRITE);
    if (wd < 0)
        return;
    for (int i = 0; i < 16; i++)
        if (cams[i].wd == wd)
            return;
    for (int i = 0; i < 16; i++)
        if (cams[i].wd <= 0) {
            cams[i].wd = wd, cams[i].opens = 0;
            return;
        }
}

static int cam_init(void) {
    ino = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (ino < 0)
        return -errno;
    sd_event_add_io(ev, NULL, ino, EPOLLIN, on_ino, NULL);
    sd_event_add_time(ev, &cam_timer, CLOCK_MONOTONIC, 0, 10000, on_cam_timer, NULL);
    sd_event_source_set_enabled(cam_timer, SD_EVENT_OFF);
    DIR *d = opendir("/dev");
    struct dirent *de;
    char p[300];
    while (d && (de = readdir(d)))
        if (!strncmp(de->d_name, "video", 5)) {
            snprintf(p, sizeof p, "/dev/%s", de->d_name);
            cam_watch(p);
        }
    if (d)
        closedir(d);
    st.have |= H_CAM;
    return 0;
}

int sys_init(void) {
    int r;
    sd_device_monitor *m;
    if ((r = sd_device_monitor_new(&m)) < 0)
        return r;
    sd_device_monitor_filter_add_match_subsystem_devtype(m, "backlight", NULL);
    sd_device_monitor_filter_add_match_subsystem_devtype(m, "video4linux", NULL);
    sd_device_monitor_attach_event(m, ev);
    sd_device_monitor_start(m, on_udev, NULL);
    if ((r = backlight_init()) < 0)
        say("brightness: disabled (%s)", strerror(-r));
    if ((r = temp_init()) < 0)
        say("temperature: disabled (%s)", strerror(-r));
    if ((r = cam_init()) < 0)
        say("camera: disabled (%s)", strerror(-r));
    return 0;
}
