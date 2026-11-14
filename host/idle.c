#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-client.h>

#include "catd.h"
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

static int on_wl(sd_event_source *s, int fd, uint32_t re, void *u) {
    if (wl_display_dispatch(dpy) < 0) {
        say("idle: wayland connection lost");
        sd_event_source_disable_unref(s);
        st.idle = 0;
        st_dirty(false);
    }
    return 0;
}

static int on_prepare(sd_event_source *s, void *u) {
    wl_display_dispatch_pending(dpy);
    wl_display_flush(dpy);
    return 0;
}

int idle_init(void) {
    if (!(dpy = wl_display_connect(NULL)))
        return -ECONNREFUSED;
    struct wl_registry *reg = wl_display_get_registry(dpy);
    wl_registry_add_listener(reg, &reg_l, NULL);
    wl_display_roundtrip(dpy);
    if (!seat || !notifier)
        return -ENOTSUP;
    const char *env = getenv("CATD_IDLE_SEC");
    long sec = env ? atol(env) : IDLE_SEC_DEFAULT;
    if (sec <= 0)
        sec = IDLE_SEC_DEFAULT;
    struct ext_idle_notification_v1 *n = ext_idle_notifier_v1_get_idle_notification(notifier, sec * 1000, seat);
    ext_idle_notification_v1_add_listener(n, &idle_l, NULL);
    wl_display_flush(dpy);
    sd_event_source *s;
    sd_event_add_io(ev, &s, wl_display_get_fd(dpy), EPOLLIN, on_wl, NULL);
    sd_event_source_set_prepare(s, on_prepare);
    sd_event_source_set_floating(s, true);
    sd_event_source_unref(s);
    st.have |= H_IDLE;
    say("idle: after %ld s", sec);
    return 0;
}
