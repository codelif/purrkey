#include <aubio/aubio.h>
#include <errno.h>
#include <math.h>
#include <pulse/pulseaudio.h>
#include <stdlib.h>
#include <string.h>

#include "catd.h"

#define RATE 48000
#define HOP 512
#define RTCLOCK_BIT (1L << 30)

struct pa_io_event {
    sd_event_source *s;
    pa_io_event_cb_t cb;
    pa_io_event_destroy_cb_t destroy;
    void *u;
};
struct pa_time_event {
    sd_event_source *s;
    pa_time_event_cb_t cb;
    pa_time_event_destroy_cb_t destroy;
    void *u;
};
struct pa_defer_event {
    sd_event_source *s;
    pa_defer_event_cb_t cb;
    pa_defer_event_destroy_cb_t destroy;
    void *u;
};

static pa_mainloop_api api;

static uint32_t to_epoll(pa_io_event_flags_t f) {
    return (f & PA_IO_EVENT_INPUT ? EPOLLIN : 0) | (f & PA_IO_EVENT_OUTPUT ? EPOLLOUT : 0);
}

static int io_cb(sd_event_source *s, int fd, uint32_t re, void *u) {
    pa_io_event *e = u;
    pa_io_event_flags_t f = (re & EPOLLIN ? PA_IO_EVENT_INPUT : 0) | (re & EPOLLOUT ? PA_IO_EVENT_OUTPUT : 0) |
                            (re & EPOLLHUP ? PA_IO_EVENT_HANGUP : 0) | (re & EPOLLERR ? PA_IO_EVENT_ERROR : 0);
    e->cb(&api, e, fd, f, e->u);
    return 0;
}

static pa_io_event *io_new(pa_mainloop_api *a, int fd, pa_io_event_flags_t f, pa_io_event_cb_t cb, void *u) {
    pa_io_event *e = calloc(1, sizeof *e);
    e->cb = cb, e->u = u;
    sd_event_add_io(ev, &e->s, fd, to_epoll(f), io_cb, e);
    return e;
}
static void io_enable(pa_io_event *e, pa_io_event_flags_t f) {
    sd_event_source_set_io_events(e->s, to_epoll(f));
}
static void io_free(pa_io_event *e) {
    sd_event_source_disable_unref(e->s);
    if (e->destroy)
        e->destroy(&api, e, e->u);
    free(e);
}
static void io_destroy(pa_io_event *e, pa_io_event_destroy_cb_t cb) { e->destroy = cb; }

static void tv_to(const struct timeval *tv, clockid_t *c, uint64_t *us) {
    long usec = tv->tv_usec;
    *c = CLOCK_REALTIME;
    if (usec & RTCLOCK_BIT) {
        *c = CLOCK_MONOTONIC;
        usec &= ~RTCLOCK_BIT;
    }
    *us = (uint64_t)tv->tv_sec * 1000000 + usec;
}

static int time_cb(sd_event_source *s, uint64_t usec, void *u) {
    pa_time_event *e = u;
    struct timeval tv = {usec / 1000000, usec % 1000000};
    e->cb(&api, e, &tv, e->u);
    return 0;
}

static void time_restart(pa_time_event *e, const struct timeval *tv) {
    e->s = sd_event_source_disable_unref(e->s);
    if (!tv)
        return;
    clockid_t c;
    uint64_t us;
    tv_to(tv, &c, &us);
    sd_event_add_time(ev, &e->s, c, us, 0, time_cb, e);
}

static pa_time_event *time_new(pa_mainloop_api *a, const struct timeval *tv, pa_time_event_cb_t cb, void *u) {
    pa_time_event *e = calloc(1, sizeof *e);
    e->cb = cb, e->u = u;
    time_restart(e, tv);
    return e;
}
static void time_free(pa_time_event *e) {
    sd_event_source_disable_unref(e->s);
    if (e->destroy)
        e->destroy(&api, e, e->u);
    free(e);
}
static void time_destroy(pa_time_event *e, pa_time_event_destroy_cb_t cb) { e->destroy = cb; }

static int defer_cb(sd_event_source *s, void *u) {
    pa_defer_event *e = u;
    e->cb(&api, e, e->u);
    return 0;
}
static pa_defer_event *defer_new(pa_mainloop_api *a, pa_defer_event_cb_t cb, void *u) {
    pa_defer_event *e = calloc(1, sizeof *e);
    e->cb = cb, e->u = u;
    sd_event_add_defer(ev, &e->s, defer_cb, e);
    sd_event_source_set_enabled(e->s, SD_EVENT_ON);
    return e;
}
static void defer_enable(pa_defer_event *e, int b) { sd_event_source_set_enabled(e->s, b ? SD_EVENT_ON : SD_EVENT_OFF); }
static void defer_free(pa_defer_event *e) {
    sd_event_source_disable_unref(e->s);
    if (e->destroy)
        e->destroy(&api, e, e->u);
    free(e);
}
static void defer_destroy(pa_defer_event *e, pa_defer_event_destroy_cb_t cb) { e->destroy = cb; }
static void quit(pa_mainloop_api *a, int r) { sd_event_exit(ev, r); }

static pa_context *ctx;
static pa_stream *cap;
static bool want_cap;
static char sink_name[256];
static uint32_t monitors[64];
static int nmon;
static int mic_count;
static aubio_tempo_t *tempo;
static fvec_t *hop_in, *beat_out;
static uint32_t hop_n;
static float level_db = -90;

static void connect_ctx(void);

static int on_retry(sd_event_source *s, uint64_t u, void *x) {
    connect_ctx();
    return 0;
}

static void got_sink(pa_context *c, const pa_sink_info *i, int eol, void *u) {
    if (eol || !i)
        return;
    unsigned v = (pa_cvolume_avg(&i->volume) * 100 + PA_VOLUME_NORM / 2) / PA_VOLUME_NORM;
    uint8_t vol = v > 255 ? 255 : v, mute = !!i->mute;
    if (!(st.have & H_VOLUME) || vol != st.volume || mute != st.muted) {
        st.volume = vol, st.muted = mute, st.have |= H_VOLUME;
        st_dirty(false);
    }
}

static void got_server(pa_context *c, const pa_server_info *i, void *u) {
    if (!i)
        return;
    snprintf(sink_name, sizeof sink_name, "%s", i->default_sink_name ? i->default_sink_name : "");
    pa_operation_unref(pa_context_get_sink_info_by_name(c, sink_name, got_sink, NULL));
}

static bool is_monitor(uint32_t idx) {
    for (int i = 0; i < nmon; i++)
        if (monitors[i] == idx)
            return true;
    return false;
}

static void got_output(pa_context *c, const pa_source_output_info *i, int eol, void *u) {
    if (!eol) {
        if (i && !i->corked && !is_monitor(i->source) && i->client != pa_context_get_index(c))
            mic_count++;
        return;
    }
    uint8_t mic = mic_count > 0;
    if (!(st.have & H_MIC) || mic != st.mic) {
        st.mic = mic, st.have |= H_MIC;
        st_dirty(false);
    }
}

static void got_source(pa_context *c, const pa_source_info *i, int eol, void *u) {
    if (!eol) {
        if (i && i->monitor_of_sink != PA_INVALID_INDEX && nmon < 64)
            monitors[nmon++] = i->index;
        return;
    }
    mic_count = 0;
    pa_operation_unref(pa_context_get_source_output_info_list(c, got_output, NULL));
}

static void refresh_mic(pa_context *c) {
    nmon = 0;
    pa_operation_unref(pa_context_get_source_info_list(c, got_source, NULL));
}

static void on_sub(pa_context *c, pa_subscription_event_type_t t, uint32_t idx, void *u) {
    unsigned fac = t & PA_SUBSCRIPTION_EVENT_FACILITY_MASK;
    if (fac == PA_SUBSCRIPTION_EVENT_SERVER)
        pa_operation_unref(pa_context_get_server_info(c, got_server, NULL));
    else if (fac == PA_SUBSCRIPTION_EVENT_SINK && sink_name[0])
        pa_operation_unref(pa_context_get_sink_info_by_name(c, sink_name, got_sink, NULL));
    else if (fac == PA_SUBSCRIPTION_EVENT_SOURCE || fac == PA_SUBSCRIPTION_EVENT_SOURCE_OUTPUT)
        refresh_mic(c);
}

static void on_read(pa_stream *s, size_t n, void *u) {
    const void *d;
    while (pa_stream_readable_size(s) > 0) {
        if (pa_stream_peek(s, &d, &n) < 0)
            return;
        if (!n)
            break;
        const float *f = d;
        for (size_t k = 0; k < n / sizeof(float); k++) {
            hop_in->data[hop_n++] = d ? f[k] : 0;
            if (hop_n < HOP)
                continue;
            hop_n = 0;
            aubio_tempo_do(tempo, hop_in, beat_out);
            float sum = 0;
            for (int j = 0; j < HOP; j++)
                sum += hop_in->data[j] * hop_in->data[j];
            float db = 10 * log10f(sum / HOP + 1e-12f);
            level_db = db > level_db ? db : level_db + (db - level_db) * 0.15f;
            float lv = (level_db + 50) / 50 * 255;
            st.level = lv < 0 ? 0 : lv > 255 ? 255 : lv;
            bool beat = beat_out->data[0] != 0;
            if (beat) {
                st.beats++;
                float p = aubio_tempo_get_period_s(tempo) * 1000;
                st.beat_ms = p > 0 && p < 65535 ? p : 0;
            }
            st_dirty(beat);
        }
        pa_stream_drop(s);
    }
}

static void cap_stop(void) {
    if (!cap)
        return;
    pa_stream_disconnect(cap);
    pa_stream_unref(cap);
    cap = NULL;
    st.level = 0;
    st_dirty(false);
}

static void cap_start(void) {
    if (cap || !ctx || pa_context_get_state(ctx) != PA_CONTEXT_READY)
        return;
    pa_sample_spec ss = {PA_SAMPLE_FLOAT32LE, RATE, 1};
    cap = pa_stream_new(ctx, "beat", &ss, NULL);
    pa_stream_set_read_callback(cap, on_read, NULL);
    pa_buffer_attr ba = {.maxlength = (uint32_t)-1, .fragsize = HOP * sizeof(float)};
    pa_stream_connect_record(cap, "@DEFAULT_MONITOR@", &ba, PA_STREAM_ADJUST_LATENCY);
}

void pulse_capture(bool on) {
    want_cap = on;
    if (on)
        cap_start();
    else
        cap_stop();
}

static void on_state(pa_context *c, void *u) {
    switch (pa_context_get_state(c)) {
    case PA_CONTEXT_READY:
        say("pulse: connected");
        pa_context_set_subscribe_callback(c, on_sub, NULL);
        pa_operation_unref(pa_context_subscribe(
            c, PA_SUBSCRIPTION_MASK_SERVER | PA_SUBSCRIPTION_MASK_SINK | PA_SUBSCRIPTION_MASK_SOURCE |
                   PA_SUBSCRIPTION_MASK_SOURCE_OUTPUT,
            NULL, NULL));
        pa_operation_unref(pa_context_get_server_info(c, got_server, NULL));
        refresh_mic(c);
        if (want_cap)
            cap_start();
        break;
    case PA_CONTEXT_FAILED:
    case PA_CONTEXT_TERMINATED:
        say("pulse: lost connection, retrying");
        if (cap)
            pa_stream_unref(cap), cap = NULL;
        pa_context_unref(c);
        ctx = NULL;
        st.have &= ~(H_VOLUME | H_MIC);
        st.level = 0;
        st_dirty(false);
        sd_event_add_time_relative(ev, NULL, CLOCK_MONOTONIC, 2000000, 0, on_retry, NULL);
        break;
    default:
        break;
    }
}

static void connect_ctx(void) {
    pa_proplist *p = pa_proplist_new();
    pa_proplist_sets(p, PA_PROP_APPLICATION_NAME, "catd");
    pa_proplist_sets(p, PA_PROP_APPLICATION_ID, "catd");
    ctx = pa_context_new_with_proplist(&api, "catd", p);
    pa_proplist_free(p);
    pa_context_set_state_callback(ctx, on_state, NULL);
    pa_context_connect(ctx, NULL, PA_CONTEXT_NOFAIL, NULL);
}

int pulse_init(void) {
    api = (pa_mainloop_api){.io_new = io_new,
                            .io_enable = io_enable,
                            .io_free = io_free,
                            .io_set_destroy = io_destroy,
                            .time_new = time_new,
                            .time_restart = time_restart,
                            .time_free = time_free,
                            .time_set_destroy = time_destroy,
                            .defer_new = defer_new,
                            .defer_enable = defer_enable,
                            .defer_free = defer_free,
                            .defer_set_destroy = defer_destroy,
                            .quit = quit};
    tempo = new_aubio_tempo("default", 2 * HOP, HOP, RATE);
    hop_in = new_fvec(HOP);
    beat_out = new_fvec(1);
    if (!tempo)
        return -ENOMEM;
    connect_ctx();
    return 0;
}
