#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <systemd/sd-bus.h>

#include "purrkeyd.h"

#define MPRIS "org.mpris.MediaPlayer2."
#define NOTIF "org.freedesktop.Notifications"
#define MAXP 16

static sd_bus *user, *sys, *mon;

typedef struct {
    char name[128], owner[32];
    bool playing;
    uint64_t since;
} player_t;
static player_t pl[MAXP];

// sd-bus driven by hand: prepare syncs fd interest and timeout, io and timer just pump it
typedef struct {
    sd_bus *b;
    lsrc_t *io, *tm, *pre;
} pump_t;

static void pump_stop(pump_t *k) {
    loop_free(k->io);
    loop_free(k->tm);
    loop_free(k->pre);
    k->io = k->tm = k->pre = NULL;
}

static void pump(pump_t *k) {
    int r;
    while ((r = sd_bus_process(k->b, NULL)) > 0)
        ;
    if (r < 0) {
        say("dbus: connection lost (%s)", strerror(-r));
        pump_stop(k);
    }
}

static void pump_io(lsrc_t *s, int fd, int ev, void *u) { pump(u); }
static void pump_tm(lsrc_t *s, void *u) { pump(u); }

static void pump_pre(lsrc_t *s, void *u) {
    pump_t *k = u;
    int e = sd_bus_get_events(k->b);
    uint64_t t;
    if (e < 0) {
        pump_stop(k);
        return;
    }
    loop_io_set(k->io, (e & POLLIN ? L_IN : 0) | (e & POLLOUT ? L_OUT : 0));
    loop_timer_set(k->tm, sd_bus_get_timeout(k->b, &t) < 0 ? L_NEVER : t);
}

static int pump_start(pump_t *k, sd_bus *b) {
    int fd = sd_bus_get_fd(b);
    if (fd < 0)
        return fd;
    k->b = b;
    k->io = loop_io(fd, L_IN, pump_io, k);
    k->tm = loop_timer(L_NEVER, pump_tm, k);
    k->pre = loop_prepare(pump_pre, k);
    return k->io && k->tm && k->pre ? 0 : -ENOMEM;
}

static pump_t user_pump, sys_pump, mon_pump;

static void music_update(void) {
    player_t *best = NULL;
    for (int i = 0; i < MAXP; i++)
        if (pl[i].name[0] && pl[i].playing && (!best || pl[i].since > best->since))
            best = &pl[i];
    uint8_t playing = best != NULL;
    if (!(st.have & H_MUSIC) || playing != st.playing) {
        if (verbose)
            say("music: %s", best ? best->name + strlen(MPRIS) : "stopped");
        st.playing = playing;
        st.have |= H_MUSIC;
        pulse_capture(playing);
        st_dirty(false);
    }
}

static player_t *player(const char *name, bool make) {
    player_t *free_slot = NULL;
    for (int i = 0; i < MAXP; i++) {
        if (pl[i].name[0] && !strcmp(pl[i].name, name))
            return &pl[i];
        if (!pl[i].name[0] && !free_slot)
            free_slot = &pl[i];
    }
    if (!make || !free_slot)
        return NULL;
    memset(free_slot, 0, sizeof *free_slot);
    snprintf(free_slot->name, sizeof free_slot->name, "%s", name);
    return free_slot;
}

static void set_status(player_t *p, const char *status) {
    bool playing = !strcmp(status, "Playing");
    if (playing != p->playing) {
        p->playing = playing;
        p->since = loop_now();
    }
}

static int got_status(sd_bus_message *m, void *u, sd_bus_error *e) {
    char *name = u;
    const char *s;
    player_t *p = player(name, false);
    if (p && !sd_bus_message_is_method_error(m, NULL) && sd_bus_message_enter_container(m, 'v', "s") >= 0 &&
        sd_bus_message_read(m, "s", &s) >= 0) {
        set_status(p, s);
        music_update();
    }
    free(name);
    return 0;
}

static void add_player(const char *name, const char *owner) {
    player_t *p = player(name, true);
    if (!p)
        return;
    snprintf(p->owner, sizeof p->owner, "%s", owner);
    sd_bus_call_method_async(user, NULL, name, "/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Properties", "Get",
                             got_status, strdup(name), "ss", "org.mpris.MediaPlayer2.Player", "PlaybackStatus");
}

static int on_owner(sd_bus_message *m, void *u, sd_bus_error *e) {
    const char *name, *old, *new;
    if (sd_bus_message_read(m, "sss", &name, &old, &new) < 0 || strncmp(name, MPRIS, strlen(MPRIS)))
        return 0;
    player_t *p = player(name, false);
    if (p)
        p->name[0] = 0;
    if (new[0])
        add_player(name, new);
    music_update();
    return 0;
}

static int on_props(sd_bus_message *m, void *u, sd_bus_error *e) {
    const char *iface, *key, *sender = sd_bus_message_get_sender(m);
    if (!sender || sd_bus_message_read(m, "s", &iface) < 0 || sd_bus_message_enter_container(m, 'a', "{sv}") < 0)
        return 0;
    while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
        if (sd_bus_message_read(m, "s", &key) < 0)
            return 0;
        const char *s;
        if (!strcmp(key, "PlaybackStatus") && sd_bus_message_enter_container(m, 'v', "s") >= 0 &&
            sd_bus_message_read(m, "s", &s) >= 0) {
            for (int i = 0; i < MAXP; i++)
                if (pl[i].name[0] && !strcmp(pl[i].owner, sender))
                    set_status(&pl[i], s);
            sd_bus_message_exit_container(m);
        } else
            sd_bus_message_skip(m, "v");
        sd_bus_message_exit_container(m);
    }
    music_update();
    return 0;
}

static int mpris_init(void) {
    sd_bus_match_signal_async(user, NULL, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                              "NameOwnerChanged", on_owner, NULL, NULL);
    sd_bus_add_match_async(user, NULL,
                           "type='signal',path='/org/mpris/MediaPlayer2',interface='org.freedesktop.DBus.Properties',"
                           "member='PropertiesChanged',arg0='org.mpris.MediaPlayer2.Player'",
                           on_props, NULL, NULL);
    sd_bus_message *r = NULL;
    sd_bus_error err = SD_BUS_ERROR_NULL;
    int ret = sd_bus_call_method(user, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                                 "ListNames", &err, &r, "");
    if (ret < 0)
        return ret;
    char **names = NULL;
    sd_bus_message_read_strv(r, &names);
    for (char **n = names; n && *n; n++) {
        if (!strncmp(*n, MPRIS, strlen(MPRIS))) {
            const char *owner;
            sd_bus_message *o = NULL;
            if (sd_bus_call_method(user, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                                   "GetNameOwner", NULL, &o, "s", *n) >= 0 &&
                sd_bus_message_read(o, "s", &owner) >= 0)
                add_player(*n, owner);
            sd_bus_message_unref(o);
        }
        free(*n);
    }
    free(names);
    sd_bus_message_unref(r);
    st.have |= H_MUSIC;
    return 0;
}

static uint32_t open_ids[64], own_id;
static int nopen;
static uint16_t own_prompt;

static void notes_update(void) {
    uint8_t o = nopen > 0;
    if (o != st.notes_open) {
        st.notes_open = o;
        st_dirty(false);
    }
}

static int on_monitor(sd_bus_message *m, void *u, sd_bus_error *e) {
    uint8_t type;
    sd_bus_message_get_type(m, &type);
    const char *member = sd_bus_message_get_member(m);
    if (type == SD_BUS_MESSAGE_METHOD_CALL && member && !strcmp(member, "Notify")) {
        const char *app;
        uint32_t replaces;
        if (sd_bus_message_read(m, "su", &app, &replaces) >= 0 && !replaces && strcmp(app, "purrkey")) {
            st.notes++;
            if (verbose)
                say("notify: new from %s", app);
            st_dirty(true);
        }
    } else if (type == SD_BUS_MESSAGE_METHOD_RETURN) {
        uint32_t id;
        const char *sig = sd_bus_message_get_signature(m, true);
        if (sig && !strcmp(sig, "u") && sd_bus_message_read(m, "u", &id) >= 0 && id != own_id) {
            for (int i = 0; i < nopen; i++)
                if (open_ids[i] == id)
                    return 1;
            if (nopen == 64)
                memmove(open_ids, open_ids + 1, --nopen * sizeof *open_ids);
            open_ids[nopen++] = id;
            notes_update();
        }
    } else if (type == SD_BUS_MESSAGE_SIGNAL && member && !strcmp(member, "NotificationClosed")) {
        uint32_t id;
        if (sd_bus_message_read(m, "u", &id) >= 0)
            for (int i = 0; i < nopen; i++)
                if (open_ids[i] == id) {
                    open_ids[i] = open_ids[--nopen];
                    notes_update();
                    break;
                }
    }
    return 1;
}

static bool proc_stat(const char *pid, char *comm, size_t cn, long *ppid, unsigned long long *start) {
    char path[300], b[1024];
    snprintf(path, sizeof path, "/proc/%s/stat", pid);
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    size_t n = fread(b, 1, sizeof b - 1, f);
    fclose(f);
    b[n] = 0;
    char *l = strchr(b, '('), *r = strrchr(b, ')');
    if (!l || !r)
        return false;
    snprintf(comm, cn, "%.*s", (int)(r - l - 1), l + 1);
    char state;
    return sscanf(r + 2, "%c %ld %*d %*d %*d %*d %*u %*u %*u %*u %*u %*u %*u %*d %*d %*d %*d %*d %*d %llu", &state, ppid,
                  start) == 3;
}

// the board can't know who asked, so guess: newest gpg process of ours, named by its parent
static void signer(char *out, size_t n) {
    out[0] = 0;
    DIR *d = opendir("/proc");
    if (!d)
        return;
    struct dirent *e;
    unsigned long long best = 0, st;
    long ppid, bp = 0;
    char comm[64];
    while ((e = readdir(d)))
        if (e->d_name[0] >= '1' && e->d_name[0] <= '9' && proc_stat(e->d_name, comm, sizeof comm, &ppid, &st) &&
            !strcmp(comm, "gpg") && st >= best) {
            struct stat sb;
            char path[300];
            snprintf(path, sizeof path, "/proc/%s", e->d_name);
            if (!stat(path, &sb) && sb.st_uid == getuid())
                best = st, bp = ppid;
        }
    closedir(d);
    if (bp <= 1)
        return;
    char path[64], b[512];
    snprintf(path, sizeof path, "/proc/%ld/cmdline", bp);
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    size_t m = fread(b, 1, sizeof b - 1, f);
    fclose(f);
    if (!m)
        return;
    b[m] = 0;
    char *a0 = strrchr(b, '/') ? strrchr(b, '/') + 1 : b;
    for (size_t i = 0; i + 1 < m; i++)
        if (!b[i])
            b[i] = ' ';
    snprintf(out, n, "%.*s", (int)n - 1, a0);
    if (strlen(out) > 60)
        strcpy(out + 57, "...");
}

void notice_prompt(const cat_prompt_evt_t *e) {
    if (e->kind != PK_GPG || !user)
        return;
    if (e->open) {
        char who[96], body[160];
        signer(who, sizeof who);
        if (*who)
            snprintf(body, sizeof body, "press the board to sign for %s", who);
        else
            snprintf(body, sizeof body, "press the board to sign");
        sd_bus_message *r = NULL;
        if (sd_bus_call_method(user, NOTIF, "/org/freedesktop/Notifications", NOTIF, "Notify", NULL, &r,
                               "susssasa{sv}i", "purrkey", own_id, "", "purrkey", body, 0, 1, "urgency", "y", 2, 0) >= 0)
            sd_bus_message_read(r, "u", &own_id);
        sd_bus_message_unref(r);
        own_prompt = e->id;
    } else if (own_id && e->id == own_prompt) {
        sd_bus_call_method(user, NOTIF, "/org/freedesktop/Notifications", NOTIF, "CloseNotification", NULL, NULL, "u",
                           own_id);
        own_id = 0;
    }
}

void notify_user(const char *body) {
    if (user)
        sd_bus_call_method(user, NOTIF, "/org/freedesktop/Notifications", NOTIF, "Notify", NULL, NULL, "susssasa{sv}i",
                           "purrkey", 0, "", "purrkey", body, 0, 1, "urgency", "y", 1, 10000);
}

static int notes_init(void) {
    int r;
    char addr[256];
    const char *env = getenv("DBUS_SESSION_BUS_ADDRESS"), *rt = getenv("XDG_RUNTIME_DIR");
    if (env)
        snprintf(addr, sizeof addr, "%s", env);
    else
        snprintf(addr, sizeof addr, "unix:path=%s/bus", rt ? rt : "/run/user/1000");
    if ((r = sd_bus_new(&mon)) < 0 || (r = sd_bus_set_monitor(mon, true)) < 0 ||
        (r = sd_bus_set_address(mon, addr)) < 0 || (r = sd_bus_set_bus_client(mon, true)) < 0 ||
        (r = sd_bus_start(mon)) < 0)
        return r;
    sd_bus_message *call = NULL;
    sd_bus_message_new_method_call(mon, &call, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                                   "org.freedesktop.DBus.Monitoring", "BecomeMonitor");
    const char *rules[] = {"type='method_call',interface='" NOTIF "',member='Notify'",
                           "type='method_return',sender='" NOTIF "'",
                           "type='signal',interface='" NOTIF "',member='NotificationClosed'", NULL};
    sd_bus_message_append_strv(call, (char **)rules);
    sd_bus_message_append(call, "u", 0);
    sd_bus_error err = SD_BUS_ERROR_NULL;
    r = sd_bus_call(mon, call, 0, &err, NULL);
    sd_bus_message_unref(call);
    if (r < 0) {
        say("notify: BecomeMonitor failed: %s", err.message);
        sd_bus_error_free(&err);
        return r;
    }
    sd_bus_add_filter(mon, NULL, on_monitor, NULL);
    pump_start(&mon_pump, mon);
    st.have |= H_NOTES;
    return 0;
}

static int batt_props(void) {
    double pct;
    int on_batt;
    sd_bus_error e = SD_BUS_ERROR_NULL;
    sd_bus_message *r = NULL;
    int ret = sd_bus_get_property(sys, "org.freedesktop.UPower", "/org/freedesktop/UPower/devices/DisplayDevice",
                                  "org.freedesktop.UPower.Device", "Percentage", &e, &r, "d");
    if (ret < 0 || sd_bus_message_read(r, "d", &pct) < 0)
        return sd_bus_message_unref(r), sd_bus_error_free(&e), ret < 0 ? ret : -EIO;
    sd_bus_message_unref(r);
    ret = sd_bus_get_property_trivial(sys, "org.freedesktop.UPower", "/org/freedesktop/UPower",
                                      "org.freedesktop.UPower", "OnBattery", &e, 'b', &on_batt);
    sd_bus_error_free(&e);
    if (ret < 0)
        return ret;
    uint8_t b = lround(pct), c = !on_batt;
    if (!(st.have & H_BATTERY) || b != st.battery || c != st.charging) {
        if (verbose && c != st.charging)
            say("battery: %s", c ? "on ac" : "on battery");
        st.battery = b, st.charging = c, st.have |= H_BATTERY;
        st_dirty(false);
    }
    return 0;
}

static int on_upower(sd_bus_message *m, void *u, sd_bus_error *e) {
    batt_props();
    return 0;
}

#define PPD "org.freedesktop.UPower.PowerProfiles"
#define PPD_PATH "/org/freedesktop/UPower/PowerProfiles"

static int power_props(void) {
    char *p = NULL;
    sd_bus_error e = SD_BUS_ERROR_NULL;
    int r = sd_bus_get_property_string(sys, PPD, PPD_PATH, PPD, "ActiveProfile", &e, &p);
    sd_bus_error_free(&e);
    if (r < 0)
        return r;
    uint8_t v = !strcmp(p, "power-saver") ? PW_SAVER : !strcmp(p, "performance") ? PW_PERFORMANCE
              : !strcmp(p, "balanced")    ? PW_BALANCED
                                          : PW_UNKNOWN;
    if (!(st.have & H_POWER) || v != st.power) {
        if (verbose)
            say("power: %s", p);
        st.power = v;
        st.have |= H_POWER;
        st_dirty(false);
    }
    free(p);
    return 0;
}

static int on_power(sd_bus_message *m, void *u, sd_bus_error *e) {
    power_props();
    return 0;
}

static int inhibit_fd = -1;

static void inhibit(void) {
    if (inhibit_fd >= 0)
        return;
    sd_bus_message *r = NULL;
    int fd;
    if (sd_bus_call_method(sys, "org.freedesktop.login1", "/org/freedesktop/login1", "org.freedesktop.login1.Manager",
                           "Inhibit", NULL, &r, "ssss", "sleep", "purrkeyd", "cat falls asleep first", "delay") >= 0 &&
        sd_bus_message_read(r, "h", &fd) >= 0)
        inhibit_fd = fcntl(fd, F_DUPFD_CLOEXEC, 3);
    sd_bus_message_unref(r);
}

static void on_release(lsrc_t *s, void *u) {
    if (inhibit_fd >= 0)
        close(inhibit_fd);
    inhibit_fd = -1;
}

static int on_sleep(sd_bus_message *m, void *u, sd_bus_error *e) {
    int going;
    if (sd_bus_message_read(m, "b", &going) < 0)
        return 0;
    if (verbose)
        say("logind: %s", going ? "suspending" : "resumed");
    st.suspend = going;
    st.have |= H_IDLE;
    st_dirty(true);
    if (going)
        loop_once(300000, on_release, NULL);
    else
        inhibit();
    return 0;
}

int bus_init(void) {
    int r;
    if ((r = sd_bus_open_user(&user)) < 0)
        return r;
    if ((r = pump_start(&user_pump, user)) < 0)
        return r;
    if ((r = mpris_init()) < 0)
        say("music: disabled (%s)", strerror(-r));
    if ((r = notes_init()) < 0)
        say("notify: disabled (%s)", strerror(-r));

    if ((r = sd_bus_open_system(&sys)) < 0)
        return r;
    if ((r = pump_start(&sys_pump, sys)) < 0)
        return r;
    sd_bus_match_signal_async(sys, NULL, "org.freedesktop.UPower", "/org/freedesktop/UPower",
                              "org.freedesktop.DBus.Properties", "PropertiesChanged", on_upower, NULL, NULL);
    sd_bus_match_signal_async(sys, NULL, "org.freedesktop.UPower", "/org/freedesktop/UPower/devices/DisplayDevice",
                              "org.freedesktop.DBus.Properties", "PropertiesChanged", on_upower, NULL, NULL);
    if ((r = batt_props()) < 0)
        say("battery: disabled (%s)", strerror(-r));
    sd_bus_match_signal_async(sys, NULL, PPD, PPD_PATH, "org.freedesktop.DBus.Properties", "PropertiesChanged",
                              on_power, NULL, NULL);
    if ((r = power_props()) < 0)
        say("power: disabled (%s)", strerror(-r));
    sd_bus_match_signal_async(sys, NULL, "org.freedesktop.login1", "/org/freedesktop/login1",
                              "org.freedesktop.login1.Manager", "PrepareForSleep", on_sleep, NULL, NULL);
    inhibit();
    st.have |= H_IDLE;
    return 0;
}
