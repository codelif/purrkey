#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/serial/IOSerialKeys.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#include "purrkeyd.h"

static IONotificationPortRef port;
static char cur[128];

static bool num_is(io_service_t s, CFStringRef key, int want) {
    CFTypeRef v = IORegistryEntrySearchCFProperty(s, kIOServicePlane, key, NULL,
                                                  kIORegistryIterateRecursively | kIORegistryIterateParents);
    int got = -1;
    bool ok = v && CFGetTypeID(v) == CFNumberGetTypeID() && CFNumberGetValue(v, kCFNumberIntType, &got) && got == want;
    if (v)
        CFRelease(v);
    return ok;
}

// the ids and serial sit on the usb device a few registry levels above the tty
static bool path_of(io_service_t s, char *out, size_t n) {
    if (!num_is(s, CFSTR("idVendor"), BOARD_VID) || !num_is(s, CFSTR("idProduct"), BOARD_PID))
        return false;
    CFTypeRef sn = IORegistryEntrySearchCFProperty(s, kIOServicePlane, CFSTR("USB Serial Number"), NULL,
                                                   kIORegistryIterateRecursively | kIORegistryIterateParents);
    bool ok = sn && CFGetTypeID(sn) == CFStringGetTypeID() &&
              CFStringCompare(sn, CFSTR(BOARD_SERIAL), 0) == kCFCompareEqualTo;
    if (sn)
        CFRelease(sn);
    if (!ok)
        return false;
    CFTypeRef p = IORegistryEntryCreateCFProperty(s, CFSTR(kIOCalloutDeviceKey), NULL, 0);
    ok = p && CFGetTypeID(p) == CFStringGetTypeID() && CFStringGetCString(p, out, n, kCFStringEncodingUTF8);
    if (p)
        CFRelease(p);
    return ok;
}

static void board_open(const char *path) {
    if (board_attached())
        return;
    int f = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (f < 0) {
        say("board: %s: %s", path, strerror(errno));
        return;
    }
    struct termios t;
    if (tcgetattr(f, &t) == 0) {
        cfmakeraw(&t);
        cfsetspeed(&t, B115200);
        tcsetattr(f, TCSANOW, &t);
    }
    tcflush(f, TCIOFLUSH);
    snprintf(cur, sizeof cur, "%s", path);
    board_attach(f);
}

static void on_added(void *u, io_iterator_t it) {
    io_service_t s;
    char p[128];
    while ((s = IOIteratorNext(it))) {
        if (path_of(s, p, sizeof p))
            board_open(p);
        IOObjectRelease(s);
    }
}

static void on_removed(void *u, io_iterator_t it) {
    io_service_t s;
    while ((s = IOIteratorNext(it))) {
        CFTypeRef p = IORegistryEntryCreateCFProperty(s, CFSTR(kIOCalloutDeviceKey), NULL, 0);
        char path[128];
        if (p && CFGetTypeID(p) == CFStringGetTypeID() && CFStringGetCString(p, path, sizeof path, kCFStringEncodingUTF8) &&
            !strcmp(path, cur) && board_attached())
            board_detach();
        if (p)
            CFRelease(p);
        IOObjectRelease(s);
    }
}

int board_init(void) {
    port = IONotificationPortCreate(kIOMainPortDefault);
    if (!port)
        return -ENOMEM;
    CFRunLoopAddSource(CFRunLoopGetMain(), IONotificationPortGetRunLoopSource(port), kCFRunLoopCommonModes);
    io_iterator_t add, rem;
    // each call consumes one reference to the matching dict
    if (IOServiceAddMatchingNotification(port, kIOFirstMatchNotification, IOServiceMatching(kIOSerialBSDServiceValue),
                                         on_added, NULL, &add) != KERN_SUCCESS ||
        IOServiceAddMatchingNotification(port, kIOTerminatedNotification, IOServiceMatching(kIOSerialBSDServiceValue),
                                         on_removed, NULL, &rem) != KERN_SUCCESS)
        return -EIO;
    on_added(NULL, add);
    on_removed(NULL, rem);
    if (!board_attached())
        say("board: not connected, waiting");
    return 0;
}
