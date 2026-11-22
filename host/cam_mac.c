#include <CoreMediaIO/CMIOHardware.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <stdlib.h>

#include "purrkeyd.h"

// cameras report whether any process has them running, no camera permission needed to ask
static CMIOObjectPropertyAddress running = {kCMIODevicePropertyDeviceIsRunningSomewhere,
                                            kCMIOObjectPropertyScopeWildcard, kCMIOObjectPropertyElementWildcard};
static CMIOObjectPropertyAddress devices = {kCMIOHardwarePropertyDevices, kCMIOObjectPropertyScopeGlobal,
                                            kCMIOObjectPropertyElementMain};
static CMIOObjectID *devs;
static UInt32 ndev;
static CMIOObjectPropertyListenerBlock changed;

static void cam_update(void) {
    uint8_t on = 0;
    for (UInt32 i = 0; i < ndev; i++) {
        UInt32 v = 0, got = 0;
        if (CMIOObjectGetPropertyData(devs[i], &running, 0, NULL, sizeof v, &got, &v) == 0 && v)
            on = 1;
    }
    if (on != st.cam) {
        if (verbose)
            say("camera: %s", on ? "on" : "off");
        st.cam = on;
        st_dirty(false);
    }
}

static void rescan(void) {
    for (UInt32 i = 0; i < ndev; i++)
        CMIOObjectRemovePropertyListenerBlock(devs[i], &running, dispatch_get_main_queue(), changed);
    free(devs);
    devs = NULL;
    ndev = 0;
    UInt32 size = 0, got = 0;
    if (CMIOObjectGetPropertyDataSize(kCMIOObjectSystemObject, &devices, 0, NULL, &size) || !size ||
        !(devs = malloc(size)) ||
        CMIOObjectGetPropertyData(kCMIOObjectSystemObject, &devices, 0, NULL, size, &got, devs)) {
        free(devs);
        devs = NULL;
    } else
        ndev = got / sizeof *devs;
    for (UInt32 i = 0; i < ndev; i++)
        CMIOObjectAddPropertyListenerBlock(devs[i], &running, dispatch_get_main_queue(), changed);
    cam_update();
}

int cam_init(void) {
    changed = ^(UInt32 n, const CMIOObjectPropertyAddress *a) {
      cam_update();
    };
    CMIOObjectAddPropertyListenerBlock(kCMIOObjectSystemObject, &devices, dispatch_get_main_queue(),
                                       ^(UInt32 n, const CMIOObjectPropertyAddress *a) {
                                         rescan();
                                       });
    rescan();
    st.have |= H_CAM;
    return 0;
}
