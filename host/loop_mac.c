#include "loop_int.h"

#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <signal.h>
#include <stdlib.h>

// everything rides the main cf run loop, so iokit, notification center and the main dispatch queue all just work
static CFRunLoopRef rl;
static CFRunLoopTimerRef timer;

typedef struct {
    CFFileDescriptorRef f;
    CFRunLoopSourceRef src;
} mfd_t;

static void enable(lsrc_t *s) {
    mfd_t *m = s->os;
    CFOptionFlags on = (s->events & L_IN ? kCFFileDescriptorReadCallBack : 0) |
                       (s->events & L_OUT ? kCFFileDescriptorWriteCallBack : 0);
    CFOptionFlags off = ~on & (kCFFileDescriptorReadCallBack | kCFFileDescriptorWriteCallBack);
    if (on)
        CFFileDescriptorEnableCallBacks(m->f, on);
    if (off)
        CFFileDescriptorDisableCallBacks(m->f, off);
}

// cf fd callbacks are one-shot, re-enable after every fire
static void fd_cb(CFFileDescriptorRef f, CFOptionFlags types, void *info) {
    lsrc_t *s = info;
    loop_fire_io(s, (types & kCFFileDescriptorReadCallBack ? L_IN : 0) |
                        (types & kCFFileDescriptorWriteCallBack ? L_OUT : 0));
    if (!s->dead)
        enable(s);
    loop_tick();
}

static void timer_cb(CFRunLoopTimerRef t, void *info) { loop_tick(); }

static void before_wait(CFRunLoopObserverRef o, CFRunLoopActivity a, void *info) {
    loop_fire_prepare();
    loop_tick();
    uint64_t d = loop_deadline(), now = loop_now();
    double in = d == L_NEVER ? 1e9 : d <= now ? 0 : (d - now) / 1e6;
    CFRunLoopTimerSetNextFireDate(timer, CFAbsoluteTimeGetCurrent() + in);
}

int os_init(void) {
    rl = CFRunLoopGetMain();
    timer = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent() + 1e9, 1e9, 0, 0, timer_cb, NULL);
    CFRunLoopAddTimer(rl, timer, kCFRunLoopCommonModes);
    CFRunLoopObserverRef o = CFRunLoopObserverCreate(NULL, kCFRunLoopBeforeWaiting, true, 0, before_wait, NULL);
    CFRunLoopAddObserver(rl, o, kCFRunLoopCommonModes);
    return 0;
}

int os_run(void) {
    while (!loop_stop)
        if (CFRunLoopRunInMode(kCFRunLoopDefaultMode, 1e9, false) == kCFRunLoopRunFinished)
            break;
    return loop_code;
}

void os_stop(void) { CFRunLoopStop(rl); }

int os_io_add(lsrc_t *s) {
    mfd_t *m = calloc(1, sizeof *m);
    CFFileDescriptorContext ctx = {0, s, NULL, NULL, NULL};
    if (!m || !(m->f = CFFileDescriptorCreate(NULL, s->fd, false, fd_cb, &ctx))) {
        free(m);
        return -1;
    }
    m->src = CFFileDescriptorCreateRunLoopSource(NULL, m->f, 0);
    CFRunLoopAddSource(rl, m->src, kCFRunLoopCommonModes);
    s->os = m;
    enable(s);
    return 0;
}

void os_io_mod(lsrc_t *s) { enable(s); }

void os_io_del(lsrc_t *s) {
    mfd_t *m = s->os;
    if (!m)
        return;
    CFRunLoopRemoveSource(rl, m->src, kCFRunLoopCommonModes);
    CFFileDescriptorInvalidate(m->f);
    CFRelease(m->src);
    CFRelease(m->f);
    free(m);
    s->os = NULL;
}

int os_sig_add(lsrc_t *s) {
    signal(s->sig, SIG_IGN);
    dispatch_source_t d = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, s->sig, 0, dispatch_get_main_queue());
    if (!d)
        return -1;
    int sig = s->sig;
    dispatch_source_set_event_handler(d, ^{
      loop_fire_sig(sig);
      loop_tick();
    });
    dispatch_resume(d);
    s->os = d;
    return 0;
}

void os_sig_del(lsrc_t *s) {
    if (s->os) {
        dispatch_source_cancel(s->os);
        dispatch_release(s->os);
        s->os = NULL;
    }
}
