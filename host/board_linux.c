#include <errno.h>
#include <fcntl.h>
#include <libudev.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include "purrkeyd.h"

static struct udev *udev;
static struct udev_monitor *mon;
static char cur[64];

static bool hex_is(struct udev_device *d, const char *attr, unsigned want) {
    const char *v = udev_device_get_sysattr_value(d, attr);
    return v && strtoul(v, NULL, 16) == want;
}

static bool is_board(struct udev_device *tty) {
    struct udev_device *itf = udev_device_get_parent_with_subsystem_devtype(tty, "usb", "usb_interface");
    struct udev_device *dev = udev_device_get_parent_with_subsystem_devtype(tty, "usb", "usb_device");
    if (!itf || !dev || !hex_is(itf, "bInterfaceNumber", 0))
        return false;
    const char *sn = udev_device_get_sysattr_value(dev, "serial");
    return hex_is(dev, "idVendor", BOARD_VID) && hex_is(dev, "idProduct", BOARD_PID) && sn && !strcmp(sn, BOARD_SERIAL);
}

static void board_open(const char *node) {
    if (board_attached() || !node)
        return;
    static int last_err;
    int f = open(node, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (f < 0) {
        if (errno != last_err)
            say("board: open %s: %s", node, strerror(errno));
        last_err = errno;
        return;
    }
    last_err = 0;
    // other programs probing the port (steam, modemmanager) knocked the link over
    if (ioctl(f, TIOCEXCL) < 0)
        say("board: exclusive lock failed: %s", strerror(errno));
    struct termios t;
    if (tcgetattr(f, &t) == 0) {
        cfmakeraw(&t);
        cfsetspeed(&t, B115200);
        tcsetattr(f, TCSANOW, &t);
    }
    tcflush(f, TCIOFLUSH);
    snprintf(cur, sizeof cur, "%s", node);
    board_attach(f);
}

static void scan(void) {
    struct udev_enumerate *e = udev_enumerate_new(udev);
    udev_enumerate_add_match_subsystem(e, "tty");
    udev_enumerate_scan_devices(e);
    struct udev_list_entry *l;
    udev_list_entry_foreach(l, udev_enumerate_get_list_entry(e)) {
        struct udev_device *d = udev_device_new_from_syspath(udev, udev_list_entry_get_name(l));
        if (d && is_board(d))
            board_open(udev_device_get_devnode(d));
        if (d)
            udev_device_unref(d);
    }
    udev_enumerate_unref(e);
}

static void on_rescan(lsrc_t *s, void *u) {
    if (!board_attached())
        scan();
    loop_timer_set(s, loop_now() + 2000000);
}

static void on_udev(lsrc_t *s, int fd, int events, void *u) {
    struct udev_device *d;
    while ((d = udev_monitor_receive_device(mon))) {
        const char *a = udev_device_get_action(d), *node = udev_device_get_devnode(d);
        if (a && !strcmp(a, "add") && is_board(d))
            board_open(node);
        else if (a && !strcmp(a, "remove") && board_attached() && node && !strcmp(node, cur))
            board_detach();
        udev_device_unref(d);
    }
}

int board_init(void) {
    if (!(udev = udev_new()) || !(mon = udev_monitor_new_from_netlink(udev, "udev")))
        return -ENOMEM;
    udev_monitor_filter_add_match_subsystem_devtype(mon, "tty", NULL);
    int r = udev_monitor_enable_receiving(mon);
    if (r < 0)
        return r;
    if (!loop_io(udev_monitor_get_fd(mon), L_IN, on_udev, NULL))
        return -ENOMEM;
    scan();
    if (!board_attached())
        say("board: not connected, waiting");
    loop_timer(loop_now() + 2000000, on_rescan, NULL);
    return 0;
}
