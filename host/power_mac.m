#import <Foundation/Foundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <IOKit/IOMessage.h>
#include <IOKit/ps/IOPSKeys.h>
#include <IOKit/ps/IOPowerSources.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <errno.h>
#include <stdlib.h>

#include "purrkeyd.h"

#define IDLE_SEC_DEFAULT 300

static io_connect_t pm;
static long idle_sec = IDLE_SEC_DEFAULT;

static void battery(void *u) {
    CFTypeRef info = IOPSCopyPowerSourcesInfo();
    CFArrayRef list = info ? IOPSCopyPowerSourcesList(info) : NULL;
    for (CFIndex i = 0; list && i < CFArrayGetCount(list); i++) {
        CFDictionaryRef d = IOPSGetPowerSourceDescription(info, CFArrayGetValueAtIndex(list, i));
        CFStringRef type = d ? CFDictionaryGetValue(d, CFSTR(kIOPSTypeKey)) : NULL;
        if (!type || CFStringCompare(type, CFSTR(kIOPSInternalBatteryType), 0))
            continue;
        int cur = 0, max = 0;
        CFNumberRef n;
        if ((n = CFDictionaryGetValue(d, CFSTR(kIOPSCurrentCapacityKey))))
            CFNumberGetValue(n, kCFNumberIntType, &cur);
        if ((n = CFDictionaryGetValue(d, CFSTR(kIOPSMaxCapacityKey))))
            CFNumberGetValue(n, kCFNumberIntType, &max);
        CFStringRef state = CFDictionaryGetValue(d, CFSTR(kIOPSPowerSourceStateKey));
        // like upower's OnBattery: charging here just means plugged in
        uint8_t b = max > 0 ? (cur * 100 + max / 2) / max : 0,
                c = state && !CFStringCompare(state, CFSTR(kIOPSACPowerValue), 0);
        if (!(st.have & H_BATTERY) || b != st.battery || c != st.charging) {
            if (verbose && c != st.charging)
                say("battery: %s", c ? "on ac" : "on battery");
            st.battery = b, st.charging = c, st.have |= H_BATTERY;
            st_dirty(false);
        }
        break;
    }
    if (list)
        CFRelease(list);
    if (info)
        CFRelease(info);
}

static void on_allow(lsrc_t *s, void *u) { IOAllowPowerChange(pm, (long)(intptr_t)u); }

// same deal as the logind delay inhibitor, the cat gets 300 ms to fall asleep before the lid goes down
static void on_power(void *u, io_service_t svc, natural_t msg, void *arg) {
    switch (msg) {
    case kIOMessageCanSystemSleep:
        IOAllowPowerChange(pm, (long)arg);
        break;
    case kIOMessageSystemWillSleep:
        if (verbose)
            say("power: suspending");
        st.suspend = 1;
        st.have |= H_IDLE;
        st_dirty(true);
        loop_once(300000, on_allow, arg);
        break;
    case kIOMessageSystemHasPoweredOn:
        if (verbose)
            say("power: resumed");
        st.suspend = 0;
        st_dirty(true);
        break;
    }
}

static void on_idle(lsrc_t *s, void *u) {
    loop_timer_set(s, loop_now() + 1000000);
    double t = CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateHIDSystemState, kCGAnyInputEventType);
    uint8_t idle = t >= idle_sec;
    if (idle != st.idle) {
        if (verbose)
            say("idle: %s", idle ? "idle" : "active");
        st.idle = idle;
        st_dirty(true);
    }
}

static void power_mode(void) {
    uint8_t v = NSProcessInfo.processInfo.lowPowerModeEnabled ? PW_SAVER : PW_BALANCED;
    if (!(st.have & H_POWER) || v != st.power) {
        if (verbose)
            say("power: %s", v == PW_SAVER ? "low power mode" : "normal");
        st.power = v;
        st.have |= H_POWER;
        st_dirty(false);
    }
}

// no public sensor api on apple silicon, so thermal pressure stands in for degrees.
// the numbers line up with the default hot (85) and pant (93) tunables
static void thermal(void) {
    static const uint8_t deg[] = {45, 70, 88, 96};
    NSProcessInfoThermalState s = NSProcessInfo.processInfo.thermalState;
    uint8_t t = deg[s <= NSProcessInfoThermalStateCritical ? s : 3];
    if (!(st.have & H_TEMP) || t != st.temp) {
        if (verbose)
            say("thermal: state %ld", (long)s);
        st.temp = t;
        st.have |= H_TEMP;
        st_dirty(false);
    }
}

static void watch(void);

int power_init(void) {
    const char *env = getenv("PURRKEY_IDLE_SEC");
    if (env && atol(env) > 0)
        idle_sec = atol(env);

    CFRunLoopSourceRef ps = IOPSNotificationCreateRunLoopSource(battery, NULL);
    if (ps) {
        CFRunLoopAddSource(CFRunLoopGetMain(), ps, kCFRunLoopCommonModes);
        CFRelease(ps);
    }
    battery(NULL);
    if (!(st.have & H_BATTERY))
        say("battery: none found");

    IONotificationPortRef port;
    io_object_t notifier;
    pm = IORegisterForSystemPower(NULL, &port, on_power, &notifier);
    if (pm)
        CFRunLoopAddSource(CFRunLoopGetMain(), IONotificationPortGetRunLoopSource(port), kCFRunLoopCommonModes);
    else
        say("power: sleep notifications unavailable");

    st.have |= H_IDLE;
    loop_timer(loop_now(), on_idle, NULL);
    say("idle: after %ld s", idle_sec);

    @autoreleasepool {
        watch();
    }
    return 0;
}

static void watch(void) {
    NSNotificationCenter *nc = NSNotificationCenter.defaultCenter;
    NSOperationQueue *main = NSOperationQueue.mainQueue;
    [nc addObserverForName:NSProcessInfoPowerStateDidChangeNotification
                    object:nil
                     queue:main
                usingBlock:^(NSNotification *n) {
                  power_mode();
                }];
    [nc addObserverForName:NSProcessInfoThermalStateDidChangeNotification
                    object:nil
                     queue:main
                usingBlock:^(NSNotification *n) {
                  thermal();
                }];
    power_mode();
    thermal();
}
