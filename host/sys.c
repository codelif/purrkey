#include <dirent.h>
#include <libudev.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/wait.h>
#include <unistd.h>

#include "purrkeyd.h"

#define CAM_DEBOUNCE 1000000

static char temp_path[300];
static int ino = -1;
static struct {
    int wd, opens;
} cams[16];
static lsrc_t *cam_timer;
static struct udev *udev;
static struct udev_monitor *mon;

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

static void backlight(struct udev_device *d) {
    const char *b = udev_device_get_sysattr_value(d, "actual_brightness"),
               *m = udev_device_get_sysattr_value(d, "max_brightness");
    if (!b || !m || atol(m) <= 0)
        return;
    long pct = (atol(b) * 100 + atol(m) / 2) / atol(m);
    if (!(st.have & H_BRIGHT) || pct != st.bright) {
        st.bright = pct;
        st.have |= H_BRIGHT;
        st_dirty(false);
    }
}

static void cam_watch(const char *node);

// monitor devices are fresh objects, so sysattrs read here are never stale
static void on_udev(lsrc_t *s, int fd, int events, void *u) {
    struct udev_device *d;
    while ((d = udev_monitor_receive_device(mon))) {
        const char *sub = udev_device_get_subsystem(d), *a = udev_device_get_action(d),
                   *node = udev_device_get_devnode(d);
        if (sub && a && !strcmp(sub, "backlight") && !strcmp(a, "change"))
            backlight(d);
        else if (sub && a && node && !strcmp(sub, "video4linux") && !strcmp(a, "add"))
            cam_watch(node);
        udev_device_unref(d);
    }
}

static int backlight_init(void) {
    struct udev_enumerate *e = udev_enumerate_new(udev);
    if (!e)
        return -ENOMEM;
    udev_enumerate_add_match_subsystem(e, "backlight");
    udev_enumerate_scan_devices(e);
    struct udev_list_entry *first = udev_enumerate_get_list_entry(e);
    struct udev_device *d = first ? udev_device_new_from_syspath(udev, udev_list_entry_get_name(first)) : NULL;
    if (d) {
        backlight(d);
        udev_device_unref(d);
    }
    udev_enumerate_unref(e);
    return d ? 0 : -ENODEV;
}

static void on_temp(lsrc_t *s, void *u) {
    loop_timer_set(s, loop_now() + 1000000);
    long t = read_long(temp_path);
    if (t < 0)
        return;
    t = (t + 500) / 1000;
    t = t < 0 ? 0 : t > 255 ? 255 : t;
    if (!(st.have & H_TEMP) || t != st.temp) {
        st.temp = t;
        st.have |= H_TEMP;
        st_dirty(false);
    }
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
    loop_timer(loop_now(), on_temp, NULL);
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

static void on_cam_timer(lsrc_t *s, void *u) { cam_set(cam_open()); }

static void on_ino(lsrc_t *s, int fd, int re, void *u) {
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
    else if (!st.cam)
        loop_timer_set(cam_timer, loop_now() + CAM_DEBOUNCE);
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
    loop_io(ino, L_IN, on_ino, NULL);
    cam_timer = loop_timer(L_NEVER, on_cam_timer, NULL);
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
    if (!(udev = udev_new()) || !(mon = udev_monitor_new_from_netlink(udev, "udev")))
        return -ENOMEM;
    udev_monitor_filter_add_match_subsystem_devtype(mon, "backlight", NULL);
    udev_monitor_filter_add_match_subsystem_devtype(mon, "video4linux", NULL);
    if ((r = udev_monitor_enable_receiving(mon)) < 0)
        return r;
    loop_io(udev_monitor_get_fd(mon), L_IN, on_udev, NULL);
    if ((r = backlight_init()) < 0)
        say("brightness: disabled (%s)", strerror(-r));
    if ((r = temp_init()) < 0)
        say("temperature: disabled (%s)", strerror(-r));
    if ((r = cam_init()) < 0)
        say("camera: disabled (%s)", strerror(-r));
    return 0;
}

void clip_code(const cat_to_value_t *v) {
    char s[16];
    int n = snprintf(s, sizeof s, "%0*u", v->digits, v->code);
    int p[2];
    if (n <= 0 || pipe(p) < 0)
        return;
    pid_t c = fork();
    if (c == 0) {
        if (fork() == 0) {
            close(p[1]);
            dup2(p[0], 0);
            close(p[0]);
            execlp("wl-copy", "wl-copy", "--paste-once", "--sensitive", (char *)NULL);
            _exit(127);
        }
        _exit(0);
    }
    close(p[0]);
    if (c > 0 && write(p[1], s, n) != n)
        say("totp: clipboard write failed");
    close(p[1]);
    memset(s, 0, sizeof s);
    if (c > 0)
        while (waitpid(c, NULL, 0) < 0 && errno == EINTR)
            ;
}
