#include <errno.h>
#include <fcntl.h>
#include <libudev.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#include "catd.h"

#define BOARD_PATH "/dev/serial/by-id/usb-Raspberry_Pi_Pico_" BOARD_SERIAL "-if00"

static struct udev *udev;
static struct udev_monitor *mon;

static void board_open(void) {
    if (board_attached())
        return;
    int f = open(BOARD_PATH, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (f < 0)
        return;
    struct termios t;
    if (tcgetattr(f, &t) == 0) {
        cfmakeraw(&t);
        cfsetspeed(&t, B115200);
        tcsetattr(f, TCSANOW, &t);
    }
    tcflush(f, TCIOFLUSH);
    board_attach(f);
}

static void on_udev(lsrc_t *s, int fd, int events, void *u) {
    struct udev_device *d;
    while ((d = udev_monitor_receive_device(mon))) {
        const char *a = udev_device_get_action(d);
        if (a && !strcmp(a, "add"))
            board_open();
        else if (a && !strcmp(a, "remove") && board_attached() && access(BOARD_PATH, F_OK) < 0)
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
    board_open();
    if (!board_attached())
        say("board: not connected, waiting");
    return 0;
}
