#import <AppKit/AppKit.h>
#include <CoreGraphics/CoreGraphics.h>
#include <dlfcn.h>

#include "purrkeyd.h"

// private skylight calls, the only way to learn which space number is active
typedef int CGSConnectionID;
extern CGSConnectionID CGSMainConnectionID(void);
extern uint64_t CGSGetActiveSpace(CGSConnectionID cid);
extern CFArrayRef CGSCopyManagedDisplaySpaces(CGSConnectionID cid);

static CGRect box = {{0, 0}, {1, 1}};
static double last_x = -1, last_y = -1;
static int (*get_brightness)(CGDirectDisplayID, float *);

static void displays(void) {
    CGDirectDisplayID ids[16];
    uint32_t n = 0;
    if (CGGetActiveDisplayList(16, ids, &n) || !n)
        return;
    CGRect u = CGDisplayBounds(ids[0]);
    for (uint32_t i = 1; i < n; i++)
        u = CGRectUnion(u, CGDisplayBounds(ids[i]));
    box = u;
    if (verbose)
        say("desktop: %gx%g at %g,%g", u.size.width, u.size.height, u.origin.x, u.origin.y);
}

static void on_reconfig(CGDirectDisplayID d, CGDisplayChangeSummaryFlags f, void *u) {
    if (!(f & kCGDisplayBeginConfigurationFlag))
        displays();
}

static void on_cursor(lsrc_t *s, void *u) {
    loop_timer_set(s, loop_now() + 50000);
    if (st.idle || st.suspend)
        return;
    CGEventRef e = CGEventCreate(NULL);
    if (!e)
        return;
    CGPoint p = CGEventGetLocation(e);
    CFRelease(e);
    if (p.x == last_x && p.y == last_y)
        return;
    last_x = p.x, last_y = p.y;
    double fx = (p.x - box.origin.x) / box.size.width, fy = (p.y - box.origin.y) / box.size.height;
    fx = fx < 0 ? 0 : fx > 1 ? 1 : fx;
    fy = fy < 0 ? 0 : fy > 1 ? 1 : fy;
    st.cur_x = fx * 65535 + 0.5;
    st.cur_y = fy * 65535 + 0.5;
    st.have |= H_CURSOR;
    st_dirty(false);
}

// spaces get numbered across all displays in order, only the direction of a change matters to the cat
static int space_index(void) {
    CGSConnectionID c = CGSMainConnectionID();
    uint64_t cur = CGSGetActiveSpace(c);
    NSArray *disp = CFBridgingRelease(CGSCopyManagedDisplaySpaces(c));
    int i = 0;
    for (NSDictionary *d in disp)
        for (NSDictionary *sp in d[@"Spaces"]) {
            i++;
            if ([sp[@"ManagedSpaceID"] unsignedLongLongValue] == cur)
                return i;
        }
    return -1;
}

static void space(void) {
    int id;
    @autoreleasepool {
        id = space_index();
    }
    if (id < 0)
        return;
    if (!(st.have & H_WORKSPACE) || id != st.workspace) {
        if (verbose)
            say("desktop: space %d", id);
        st.workspace = id;
        st.have |= H_WORKSPACE;
        st_dirty(true);
    }
}

static CGDirectDisplayID builtin(void) {
    CGDirectDisplayID ids[16];
    uint32_t n = 0;
    CGGetOnlineDisplayList(16, ids, &n);
    for (uint32_t i = 0; i < n; i++)
        if (CGDisplayIsBuiltin(ids[i]))
            return ids[i];
    return kCGNullDirectDisplay;
}

// no change notification for brightness, so poll it quick enough that the squint still lands
static void on_bright(lsrc_t *s, void *u) {
    loop_timer_set(s, loop_now() + 250000);
    CGDirectDisplayID d = builtin();
    float f;
    if (d == kCGNullDirectDisplay || get_brightness(d, &f))
        return;
    uint8_t pct = lroundf(f * 100);
    if (!(st.have & H_BRIGHT) || pct != st.bright) {
        st.bright = pct;
        st.have |= H_BRIGHT;
        st_dirty(false);
    }
}

int desk_init(void) {
    displays();
    CGDisplayRegisterReconfigurationCallback(on_reconfig, NULL);
    loop_timer(loop_now() + 50000, on_cursor, NULL);

    @autoreleasepool {
        [NSWorkspace.sharedWorkspace.notificationCenter addObserverForName:NSWorkspaceActiveSpaceDidChangeNotification
                                                                    object:nil
                                                                     queue:NSOperationQueue.mainQueue
                                                                usingBlock:^(NSNotification *n) {
                                                                  space();
                                                                }];
    }
    space();
    if (!(st.have & H_WORKSPACE))
        say("desktop: space number unavailable");

    void *ds = dlopen("/System/Library/PrivateFrameworks/DisplayServices.framework/DisplayServices", RTLD_LAZY);
    if (ds && (get_brightness = (int (*)(CGDirectDisplayID, float *))dlsym(ds, "DisplayServicesGetBrightness")))
        loop_timer(loop_now(), on_bright, NULL);
    else
        say("brightness: displayservices unavailable");
    return 0;
}
