#import <CoreAudio/AudioHardwareTapping.h>
#import <CoreAudio/CATapDescription.h>
#import <Foundation/Foundation.h>
#include <CoreAudio/CoreAudio.h>
#include <aubio/aubio.h>
#include <libproc.h>
#include <math.h>
#include <unistd.h>

#include "purrkeyd.h"

#define HOP 512

static AudioObjectID out_dev = kAudioObjectUnknown;
static AudioObjectPropertyListenerBlock vol_changed, mic_changed;

static AudioObjectPropertyAddress addr(AudioObjectPropertySelector s, AudioObjectPropertyScope sc,
                                       AudioObjectPropertyElement e) {
    return (AudioObjectPropertyAddress){s, sc, e};
}

static bool get_f32(AudioObjectID o, AudioObjectPropertyAddress a, Float32 *v) {
    UInt32 n = sizeof *v;
    return AudioObjectHasProperty(o, &a) && !AudioObjectGetPropertyData(o, &a, 0, NULL, &n, v);
}

static bool get_u32(AudioObjectID o, AudioObjectPropertyAddress a, UInt32 *v) {
    UInt32 n = sizeof *v;
    return AudioObjectHasProperty(o, &a) && !AudioObjectGetPropertyData(o, &a, 0, NULL, &n, v);
}

// a lot of devices only expose per-channel volume, so fall back to averaging the first two
static const AudioObjectPropertyElement vol_elems[] = {kAudioObjectPropertyElementMain, 1, 2};

static void volume(void) {
    Float32 v, sum = 0;
    int n = 0;
    if (get_f32(out_dev, addr(kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput, 0), &v))
        sum = v, n = 1;
    else
        for (int i = 1; i < 3; i++)
            if (get_f32(out_dev, addr(kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput, i), &v))
                sum += v, n++;
    UInt32 m = 0;
    if (!get_u32(out_dev, addr(kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, 0), &m))
        get_u32(out_dev, addr(kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, 1), &m);
    if (!n) {
        if (st.have & H_VOLUME) {
            st.have &= ~H_VOLUME;
            st_dirty(false);
        }
        return;
    }
    uint8_t vol = lroundf(sum / n * 100), mute = !!m;
    if (!(st.have & H_VOLUME) || vol != st.volume || mute != st.muted) {
        st.volume = vol, st.muted = mute, st.have |= H_VOLUME;
        st_dirty(false);
    }
}

static void watch_volume(AudioObjectID d, bool on) {
    for (int i = 0; i < 3; i++) {
        AudioObjectPropertyAddress a[] = {
            addr(kAudioDevicePropertyVolumeScalar, kAudioObjectPropertyScopeOutput, vol_elems[i]),
            addr(kAudioDevicePropertyMute, kAudioObjectPropertyScopeOutput, vol_elems[i])};
        for (int k = 0; k < 2; k++) {
            if (!AudioObjectHasProperty(d, &a[k]))
                continue;
            if (on)
                AudioObjectAddPropertyListenerBlock(d, &a[k], dispatch_get_main_queue(), vol_changed);
            else
                AudioObjectRemovePropertyListenerBlock(d, &a[k], dispatch_get_main_queue(), vol_changed);
        }
    }
}

static void capture_restart(void);
static void capture_open(void);

static void default_output(void) {
    AudioObjectID d = kAudioObjectUnknown;
    UInt32 n = sizeof d;
    AudioObjectPropertyAddress a = addr(kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, 0);
    AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, NULL, &n, &d);
    if (d == out_dev)
        return;
    if (out_dev != kAudioObjectUnknown)
        watch_volume(out_dev, false);
    out_dev = d;
    if (d != kAudioObjectUnknown)
        watch_volume(d, true);
    volume();
    capture_restart();
}

// process objects (14.2+) say who is recording, which beats guessing from device-wide running flags
static AudioObjectID *procs;
static UInt32 nproc;

// system daemons like corespeechd keep a mic open all day for hey siri, apps are what count
static bool daemon_pid(pid_t pid) {
    static const char *dirs[] = {"/System/Library/", "/usr/libexec/", "/usr/sbin/"};
    char path[PROC_PIDPATHINFO_MAXSIZE];
    if (proc_pidpath(pid, path, sizeof path) <= 0)
        return false;
    for (size_t i = 0; i < sizeof dirs / sizeof *dirs; i++)
        if (!strncmp(path, dirs[i], strlen(dirs[i])))
            return true;
    return false;
}

static void mic(void) {
    pid_t me = getpid();
    uint8_t on = 0;
    for (UInt32 i = 0; i < nproc && !on; i++) {
        UInt32 run = 0;
        pid_t pid = 0;
        UInt32 n = sizeof pid;
        AudioObjectPropertyAddress a = addr(kAudioProcessPropertyPID, kAudioObjectPropertyScopeGlobal, 0);
        if (AudioObjectGetPropertyData(procs[i], &a, 0, NULL, &n, &pid) || pid == me || daemon_pid(pid))
            continue;
        if (get_u32(procs[i], addr(kAudioProcessPropertyIsRunningInput, kAudioObjectPropertyScopeGlobal, 0), &run) &&
            run)
            on = 1;
    }
    if (!(st.have & H_MIC) || on != st.mic) {
        if (verbose)
            say("mic: %s", on ? "in use" : "idle");
        st.mic = on, st.have |= H_MIC;
        st_dirty(false);
    }
}

static void rescan_procs(void) {
    AudioObjectPropertyAddress run = addr(kAudioProcessPropertyIsRunningInput, kAudioObjectPropertyScopeGlobal, 0);
    for (UInt32 i = 0; i < nproc; i++)
        AudioObjectRemovePropertyListenerBlock(procs[i], &run, dispatch_get_main_queue(), mic_changed);
    free(procs);
    procs = NULL;
    nproc = 0;
    AudioObjectPropertyAddress a = addr(kAudioHardwarePropertyProcessObjectList, kAudioObjectPropertyScopeGlobal, 0);
    UInt32 size = 0;
    if (!AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &a, 0, NULL, &size) && size &&
        (procs = malloc(size)) && !AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, NULL, &size, procs))
        nproc = size / sizeof *procs;
    for (UInt32 i = 0; i < nproc; i++)
        AudioObjectAddPropertyListenerBlock(procs[i], &run, dispatch_get_main_queue(), mic_changed);
    mic();
}

// beat tracking runs on its own queue straight off the tap, results hop to the main queue
static dispatch_queue_t dsp;
static bool want_cap;
static AudioObjectID tap = kAudioObjectUnknown, agg = kAudioObjectUnknown;
static AudioDeviceIOProcID proc;
static aubio_tempo_t *tempo;
static fvec_t *hop_in, *beat_out;
static uint32_t hop_n;
static float level_db = -90;
static uint32_t generation;

static void capture_stop(void) {
    generation++;
    if (proc) {
        AudioDeviceStop(agg, proc);
        AudioDeviceDestroyIOProcID(agg, proc);
        proc = NULL;
    }
    if (agg != kAudioObjectUnknown)
        AudioHardwareDestroyAggregateDevice(agg);
    if (tap != kAudioObjectUnknown)
        AudioHardwareDestroyProcessTap(tap);
    agg = tap = kAudioObjectUnknown;
    // drain the dsp queue before tearing aubio down under it
    dispatch_sync(dsp, ^{
      if (tempo)
          del_aubio_tempo(tempo), del_fvec(hop_in), del_fvec(beat_out);
      tempo = NULL;
    });
    st.level = 0;
    st_dirty(false);
}

static void hop(uint32_t gen) {
    aubio_tempo_do(tempo, hop_in, beat_out);
    float sum = 0;
    for (int j = 0; j < HOP; j++)
        sum += hop_in->data[j] * hop_in->data[j];
    float db = 10 * log10f(sum / HOP + 1e-12f);
    level_db = db > level_db ? db : level_db + (db - level_db) * 0.15f;
    float lv = (level_db + 50) / 50 * 255;
    uint8_t level = lv < 0 ? 0 : lv > 255 ? 255 : lv;
    bool beat = beat_out->data[0] != 0;
    float p = beat ? aubio_tempo_get_period_s(tempo) * 1000 : 0;
    dispatch_async(dispatch_get_main_queue(), ^{
      if (gen != generation)
          return;
      st.level = level;
      if (beat) {
          st.beats++;
          st.beat_ms = p > 0 && p < 65535 ? p : 0;
      }
      st_dirty(beat);
    });
}

static void capture_start(void) {
    if (tap != kAudioObjectUnknown || out_dev == kAudioObjectUnknown)
        return;
    @autoreleasepool {
        capture_open();
    }
}

static void capture_open(void) {
    CATapDescription *desc = [[CATapDescription alloc] initMonoGlobalTapButExcludeProcesses:@[]];
    desc.privateTap = YES;
    desc.name = @"purrkeyd beat tap";
    OSStatus e = AudioHardwareCreateProcessTap(desc, &tap);
    if (e) {
        say("audio: tap failed (%d)", (int)e);
        tap = kAudioObjectUnknown;
        return;
    }
    CFStringRef out_uid = NULL;
    UInt32 n = sizeof out_uid;
    AudioObjectPropertyAddress a = addr(kAudioDevicePropertyDeviceUID, kAudioObjectPropertyScopeGlobal, 0);
    AudioObjectGetPropertyData(out_dev, &a, 0, NULL, &n, &out_uid);
    NSString *tap_uid = desc.UUID.UUIDString;
    if (!out_uid) {
        capture_stop();
        return;
    }
    // the output device is the clock, the tap rides along as the only input
    NSDictionary *d = @{
        @kAudioAggregateDeviceNameKey : @"purrkeyd beat tap",
        @kAudioAggregateDeviceUIDKey : NSUUID.UUID.UUIDString,
        @kAudioAggregateDeviceMainSubDeviceKey : (__bridge NSString *)out_uid,
        @kAudioAggregateDeviceIsPrivateKey : @YES,
        @kAudioAggregateDeviceIsStackedKey : @NO,
        @kAudioAggregateDeviceTapAutoStartKey : @YES,
        @kAudioAggregateDeviceSubDeviceListKey : @[ @{@kAudioSubDeviceUIDKey : (__bridge NSString *)out_uid} ],
        @kAudioAggregateDeviceTapListKey :
            @[ @{@kAudioSubTapDriftCompensationKey : @YES, @kAudioSubTapUIDKey : tap_uid} ],
    };
    e = AudioHardwareCreateAggregateDevice((__bridge CFDictionaryRef)d, &agg);
    CFRelease(out_uid);
    if (e) {
        say("audio: aggregate failed (%d)", (int)e);
        agg = kAudioObjectUnknown;
        capture_stop();
        return;
    }
    Float64 rate = 48000;
    n = sizeof rate;
    a = addr(kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, 0);
    AudioObjectGetPropertyData(agg, &a, 0, NULL, &n, &rate);
    uint32_t gen = generation;
    dispatch_sync(dsp, ^{
      tempo = new_aubio_tempo("default", 2 * HOP, HOP, (uint_t)rate);
      hop_in = new_fvec(HOP);
      beat_out = new_fvec(1);
      hop_n = 0;
      level_db = -90;
    });
    e = AudioDeviceCreateIOProcIDWithBlock(
        &proc, agg, dsp, ^(const AudioTimeStamp *now, const AudioBufferList *in, const AudioTimeStamp *it,
                           AudioBufferList *out, const AudioTimeStamp *ot) {
          if (!tempo)
              return;
          for (UInt32 b = 0; b < in->mNumberBuffers; b++) {
              const AudioBuffer *buf = &in->mBuffers[b];
              const float *f = buf->mData;
              UInt32 ch = buf->mNumberChannels ? buf->mNumberChannels : 1;
              UInt32 frames = buf->mDataByteSize / sizeof(float) / ch;
              for (UInt32 k = 0; f && k < frames; k++) {
                  float s = 0;
                  for (UInt32 c = 0; c < ch; c++)
                      s += f[k * ch + c];
                  hop_in->data[hop_n++] = s / ch;
                  if (hop_n == HOP) {
                      hop_n = 0;
                      hop(gen);
                  }
              }
              break;
          }
        });
    if (e || (e = AudioDeviceStart(agg, proc))) {
        say("audio: capture start failed (%d)", (int)e);
        capture_stop();
        return;
    }
    if (verbose)
        say("audio: capturing at %g hz", rate);
}

static void capture_restart(void) {
    if (tap != kAudioObjectUnknown)
        capture_stop();
    if (want_cap)
        capture_start();
}

void audio_capture(bool on) {
    want_cap = on;
    if (on)
        capture_start();
    else if (tap != kAudioObjectUnknown)
        capture_stop();
}

int audio_init(void) {
    dsp = dispatch_queue_create("purrkeyd.dsp", DISPATCH_QUEUE_SERIAL);
    vol_changed = ^(UInt32 n, const AudioObjectPropertyAddress *a) {
      volume();
    };
    mic_changed = ^(UInt32 n, const AudioObjectPropertyAddress *a) {
      mic();
    };
    AudioObjectPropertyAddress a = addr(kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, 0);
    AudioObjectAddPropertyListenerBlock(kAudioObjectSystemObject, &a, dispatch_get_main_queue(),
                                        ^(UInt32 n, const AudioObjectPropertyAddress *x) {
                                          default_output();
                                        });
    a = addr(kAudioHardwarePropertyProcessObjectList, kAudioObjectPropertyScopeGlobal, 0);
    AudioObjectAddPropertyListenerBlock(kAudioObjectSystemObject, &a, dispatch_get_main_queue(),
                                        ^(UInt32 n, const AudioObjectPropertyAddress *x) {
                                          rescan_procs();
                                        });
    default_output();
    rescan_procs();
    return 0;
}
