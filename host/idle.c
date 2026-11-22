#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-client.h>

#include "purrkeyd.h"
#include "idle-proto.h"

#define IDLE_SEC_DEFAULT 300

static struct wl_display *dpy;
static struct wl_seat *seat;
static struct ext_idle_notifier_v1 *notifier;

static void idled(void *d, struct ext_idle_notification_v1 *n) {
    if (verbose)
        say("idle: idle");
    st.idle = 1;
    st_dirty(true);
}

static void resumed(void *d, struct ext_idle_notification_v1 *n) {
    if (verbose)
        say("idle: active");
    st.idle = 0;
    st_dirty(true);
}

static const struct ext_idle_notification_v1_listener idle_l = {idled, resumed};

static void global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t ver) {
    if (!strcmp(iface, wl_seat_interface.name) && !seat)
        seat = wl_registry_bind(r, name, &wl_seat_interface, 1);
    else if (!strcmp(iface, ext_idle_notifier_v1_interface.name))
        notifier = wl_registry_bind(r, name, &ext_idle_notifier_v1_interface, 1);
}

static void global_remove(void *d, struct wl_registry *r, uint32_t name) {}

static const struct wl_registry_listener reg_l = {global, global_remove};

static lsrc_t *wl_io, *wl_pre;

static void on_wl(lsrc_t *s, int fd, int re, void *u) {
    if (wl_display_dispatch(dpy) < 0) {
        say("idle: wayland connection lost");
        loop_free(wl_io);
        loop_free(wl_pre);
        st.idle = 0;
        st_dirty(false);
    }
}

static void on_prepare(lsrc_t *s, void *u) {
    wl_display_dispatch_pending(dpy);
    wl_display_flush(dpy);
}

int idle_init(void) {
    if (!(dpy = wl_display_connect(NULL)))
        return -ECONNREFUSED;
    struct wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &reg_l, NULL);
    wl_display_roundtrip(dpy);
    if (!seat || !notifier)
        return -ENOTSUP;
    const char *env = getenv("PURRKEY_IDLE_SEC");
    long sec = env ? atol(env) : IDLE_SEC_DEFAULT;
    if (sec <= 0)
        sec = IDLE_SEC_DEFAULT;
    struct ext_idle_notification_v1 *n = ext_idle_notifier_v1_get_idle_notification(notifier, sec * 1000, seat);
    ext_idle_notification_v1_add_listener(n, &idle_l, NULL);
    wl_display_flush(dpy);
    wl_io = loop_io(wl_display_get_fd(dpy), L_IN, on_wl, NULL);
    wl_pre = loop_prepare(on_prepare, NULL);
    st.have |= H_IDLE;
    say("idle: after %ld s", sec);
    return 0;
}
