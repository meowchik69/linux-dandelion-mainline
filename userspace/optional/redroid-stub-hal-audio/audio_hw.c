/*
 * audio_hw.c — legacy ALSA audio HAL (audio.primary.*.so) for Redmi 9A (dandelion)
 *
 * Drives kernel ALSA card 0 directly via tinyalsa compiled statically into this
 * library:
 *   Playback: /dev/snd/pcmC0D0p (card 0, device 0), 48000 Hz, S16_LE, 2ch
 *   Capture:  /dev/snd/pcmC0D2c (card 0, device 2), 48000 Hz, S16_LE, 2ch -> mono
 * Routing uses MT6357 mixer controls by name (with verified numid-1 index
 * fallback) and /sys/class/extcon/extcon0/state for headphone hotplug detection.
 */

#define LOG_TAG "DandelionAudioHAL"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <android/log.h>
#include <hardware/audio.h>
#include <hardware/hardware.h>
#include <system/audio.h>
#include <tinyalsa/asoundlib.h>

#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

#define CARD_NUM 0
#define PCM_OUT_DEV 0
#define PCM_IN_DEV 2

#define SAMPLE_RATE 48000u
#define PERIOD_SIZE 1024u
#define PERIOD_COUNT 4u
#define PCM_OUT_CHANNELS 2u
#define PCM_IN_HW_CHANNELS 2u
#define HP_OUT_DEVICES_MASK ((audio_devices_t)(AUDIO_DEVICE_OUT_WIRED_HEADSET | AUDIO_DEVICE_OUT_WIRED_HEADPHONE))

#define EXTCON_STATE_PATH "/sys/class/extcon/extcon0/state"
#define EXTCON_POLL_INTERVAL_MS 500ULL

#define ROUTE_SPEAKER 0
#define ROUTE_HEADPHONE 1

enum ctl_slot {
    CTL_LINEOUT_VOL = 0,
    CTL_LINEOUT_SRC,
    CTL_SPEAKER_SW,
    CTL_HP_VOL,
    CTL_HP_L_SRC,
    CTL_HP_R_SRC,
    CTL_HP_SW,
    CTL_MIC_TYPE,
    CTL_PGA_L,
    CTL_MIC_VOL,
    CTL_MAIN_MIC_SW,
    CTL_AFE_DL1,
    CTL_AFE_DL2,
    CTL_AFE_UL1,
    CTL_AFE_UL2,
    CTL_COUNT
};

struct ctl_spec {
    const char *name;
    const char *alt_name;
    unsigned int numid; /* kernel ALSA numid (1-based), verified from alsa_tool */
};

static const struct ctl_spec k_ctl_specs[CTL_COUNT] = {
    [CTL_LINEOUT_VOL]  = { "Lineout Volume", "Line Out Volume", 37 },
    [CTL_LINEOUT_SRC]  = { "Line Out Source", "Line out source", 47 },
    [CTL_SPEAKER_SW]   = { "Speaker Switch", "Speaker Playback Switch", 40 },
    [CTL_HP_VOL]       = { "Headphone Volume", NULL, 35 },
    [CTL_HP_L_SRC]     = { "Headphone Left Source", "Headphone Left source", 50 },
    [CTL_HP_R_SRC]     = { "Headphone Right Source", "Headphone Right source", 49 },
    [CTL_HP_SW]        = { "Headphone Switch", NULL, 41 },
    [CTL_MIC_TYPE]     = { "Mic Type Mux", "Mic Type Select", 45 },
    [CTL_PGA_L]        = { "PGA L Mux", "PGA L Select", 43 },
    [CTL_MIC_VOL]      = { "Mic Volume", NULL, 39 },
    [CTL_MAIN_MIC_SW]  = { "Main Mic Switch", NULL, 42 },
    [CTL_AFE_DL1]      = { "ADDA_DL_CH1 DL1_CH1", NULL, 23 },
    [CTL_AFE_DL2]      = { "ADDA_DL_CH2 DL1_CH2", NULL, 28 },
    [CTL_AFE_UL1]      = { "UL1_CH1 ADDA_UL_CH1", NULL, 1 },
    [CTL_AFE_UL2]      = { "UL1_CH2 ADDA_UL_CH2", NULL, 2 },
};

struct audio_device_priv {
    struct audio_hw_device hw_dev;
    pthread_mutex_t lock;       /* protects mixer handle, ctl cache and device fields */
    struct mixer *mixer;
    struct mixer_ctl *ctl_cache[CTL_COUNT];
    bool ctl_cache_init;
    bool mic_mute;
    bool master_mute;
    float voice_volume;
    float master_volume;
    audio_mode_t mode;
    audio_devices_t last_routing;
};

struct stream_out_priv {
    struct audio_stream_out stream;
    pthread_mutex_t lock;
    struct audio_device_priv *adev;
    struct pcm *pcm;
    audio_io_handle_t handle;
    audio_devices_t devices;            /* last requested devices mask */
    audio_devices_t reported_devices;   /* effective routing mask */
    audio_channel_mask_t channel_mask;
    audio_output_flags_t flags;
    uint32_t sample_rate;
    uint32_t period_size;
    int standby;
    int cur_route;                      /* ROUTE_SPEAKER or ROUTE_HEADPHONE */
    bool route_dirty;                   /* force mixer re-apply */
    bool extcon_hp;                     /* last observed extcon HEADPHONE=1 */
    uint64_t last_extcon_ms;
    uint64_t frames_written_total;      /* not reset on standby (presentation pos) */
    uint64_t frames_since_standby;      /* reset on PCM open (render position) */
    float vol_left;
    float vol_right;
    unsigned int err_count;
};

struct stream_in_priv {
    struct audio_stream_in stream;
    pthread_mutex_t lock;
    struct audio_device_priv *adev;
    struct pcm *pcm;
    audio_io_handle_t handle;
    audio_devices_t devices;
    audio_channel_mask_t channel_mask;
    audio_input_flags_t flags;
    audio_source_t source;
    uint32_t sample_rate;
    uint32_t period_size;
    uint32_t out_channels;              /* 1 (mono downmix) or 2 (pass-through) */
    int standby;
    uint64_t frames_read_total;
    uint64_t frames_since_standby;
    unsigned int err_count;
};

/* ------------------------------------------------------------------------- */
/* Helpers                                                                   */
/* ------------------------------------------------------------------------- */

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static void get_monotonic_ts(struct timespec *ts)
{
    if (!ts) {
        return;
    }
    if (clock_gettime(CLOCK_MONOTONIC, ts) != 0) {
        ts->tv_sec = 0;
        ts->tv_nsec = 0;
    }
}

/*
 * Returns headset/headphone plugged state. *has_mic_out (if non-NULL) gets
 * whether a microphone-equipped headset (MICROPHONE=1) is reported.
 */
static bool read_extcon_headphone(bool *has_mic_out)
{
    char buf[256];
    int fd = open(EXTCON_STATE_PATH, O_RDONLY | O_CLOEXEC);
    ssize_t n;
    bool hp = false;
    bool mic = false;

    if (has_mic_out) {
        *has_mic_out = false;
    }
    if (fd < 0) {
        return false;
    }
    n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) {
        return false;
    }
    buf[n] = '\0';
    if (strstr(buf, "HEADPHONE=1") != NULL) {
        hp = true;
    }
    if (strstr(buf, "MICROPHONE=1") != NULL) {
        mic = true;
    }
    if (has_mic_out) {
        *has_mic_out = mic;
    }
    return hp;
}

static struct audio_device_priv *dev_priv(const struct audio_hw_device *dev)
{
    return (struct audio_device_priv *)dev;
}

static struct audio_device_priv *out_adev(struct stream_out_priv *out)
{
    return out->adev;
}

static struct mixer *ensure_mixer_locked(struct audio_device_priv *d)
{
    if (!d->mixer) {
        d->mixer = mixer_open(CARD_NUM);
        if (!d->mixer) {
            ALOGW("mixer_open(%d) failed; will retry on next route update", CARD_NUM);
        }
    }
    return d->mixer;
}

static struct mixer_ctl *get_ctl_locked(struct audio_device_priv *d, enum ctl_slot slot)
{
    struct mixer *m;
    struct mixer_ctl *ctl = NULL;

    if (slot < 0 || slot >= CTL_COUNT) {
        return NULL;
    }
    if (d->ctl_cache[slot]) {
        return d->ctl_cache[slot];
    }
    m = ensure_mixer_locked(d);
    if (!m) {
        return NULL;
    }

    /* Primary: exact string lookup by name (immune to index shifts). */
    ctl = mixer_get_ctl_by_name(m, k_ctl_specs[slot].name);
    if (!ctl && k_ctl_specs[slot].alt_name) {
        ctl = mixer_get_ctl_by_name(m, k_ctl_specs[slot].alt_name);
    }
    if (!ctl && k_ctl_specs[slot].name) {
        /* Case-insensitive fallback in case driver label casing differs. */
        int n = mixer_get_num_ctls(m);
        for (int i = 0; i < n; i++) {
            struct mixer_ctl *c = mixer_get_ctl(m, i);
            const char *cn = c ? mixer_ctl_get_name(c) : NULL;
            if (cn && strcasecmp(cn, k_ctl_specs[slot].name) == 0) {
                ctl = c;
                ALOGI("control '%s' matched case-insensitively as '%s'",
                      k_ctl_specs[slot].name, cn);
                break;
            }
        }
    }
    /* Verified fallback: kernel numid N == ELEM_LIST index N-1 == tinyalsa ctl index. */
    if (!ctl) {
        int n = mixer_get_num_ctls(m);
        unsigned int idx = k_ctl_specs[slot].numid - 1;
        if ((int)idx < n) {
            ctl = mixer_get_ctl(m, idx);
            if (ctl) {
                ALOGW("control '%s' not found by name; using numid=%u index fallback ('%s')",
                      k_ctl_specs[slot].name, k_ctl_specs[slot].numid, mixer_ctl_get_name(ctl));
            }
        }
    }
    if (!ctl) {
        ALOGW("mixer control '%s' (numid %u) unavailable; skipping it",
              k_ctl_specs[slot].name, k_ctl_specs[slot].numid);
        return NULL;
    }
    d->ctl_cache[slot] = ctl;
    return ctl;
}

/* Set an integer/boolean control across all its value indices (L/R pairs). */
static void ctl_set_int(struct audio_device_priv *d, enum ctl_slot slot, int val)
{
    struct mixer_ctl *ctl;
    unsigned int n;
    int rc;

    pthread_mutex_lock(&d->lock);
    ctl = get_ctl_locked(d, slot);
    if (!ctl) {
        pthread_mutex_unlock(&d->lock);
        return;
    }
    n = mixer_ctl_get_num_values(ctl);
    if (n == 0) {
        n = 1;
    }
    for (unsigned int i = 0; i < n; i++) {
        rc = mixer_ctl_set_value(ctl, i, val);
        if (rc < 0) {
            ALOGW("mixer_ctl_set_value('%s', %u, %d) failed rc=%d",
                  k_ctl_specs[slot].name, i, val, rc);
        }
    }
    pthread_mutex_unlock(&d->lock);
}

/*
 * Set an enumerated control by label (case-insensitive match over enum strings),
 * falling back to the verified numeric enum index if label is not listed.
 */
static void ctl_set_enum(struct audio_device_priv *d, enum ctl_slot slot,
                         const char *label, int fallback_val)
{
    struct mixer_ctl *ctl;
    int matched = -1;

    pthread_mutex_lock(&d->lock);
    ctl = get_ctl_locked(d, slot);
    if (!ctl) {
        pthread_mutex_unlock(&d->lock);
        return;
    }

    int num_enums = mixer_ctl_get_num_enums(ctl);
    for (int i = 0; i < num_enums; i++) {
        const char *es = mixer_ctl_get_enum_string(ctl, i);
        if (es && label && strcasecmp(es, label) == 0) {
            matched = i;
            break;
        }
    }
    if (matched < 0 && label) {
        /* Some kernels report labels such as "2" or "Playback" variants; try tinyalsa helper. */
        if (mixer_ctl_set_enum_by_string(ctl, label) == 0) {
            pthread_mutex_unlock(&d->lock);
            return;
        }
    }

    int val = (matched >= 0) ? matched : fallback_val;
    unsigned int nv = mixer_ctl_get_num_values(ctl);
    if (nv == 0) {
        nv = 1;
    }
    for (unsigned int j = 0; j < nv; j++) {
        if (mixer_ctl_set_value(ctl, j, val) < 0) {
            ALOGW("enum set '%s' value %d failed", k_ctl_specs[slot].name, val);
        }
    }
    pthread_mutex_unlock(&d->lock);
}

static void apply_mic_route(struct audio_device_priv *d, bool mute)
{
    ctl_set_enum(d, CTL_MIC_TYPE, "ACC", 1);
    ctl_set_enum(d, CTL_PGA_L, "AIN0", 1);
    ctl_set_int(d, CTL_MIC_VOL, 3);
    ctl_set_int(d, CTL_AFE_UL1, 1);
    ctl_set_int(d, CTL_AFE_UL2, 1);
    ctl_set_int(d, CTL_MAIN_MIC_SW, mute ? 0 : 1);
}

/*
 * Apply playback mixer route. Must be called BEFORE pcm_open for a stopped path:
 * enabling Speaker Switch / HP AFE links after FE PCM hw_params caused
 * "ASoC: no backend DAIs enabled" on dandelion.
 */
static void apply_output_route(struct audio_device_priv *d, int route_hp, bool mic_mute_unused)
{
    (void)mic_mute_unused;
    /* Downlink AFE DAI -> ADDA links for both speaker and headphone playback. */
    ctl_set_int(d, CTL_AFE_DL1, 1);
    ctl_set_int(d, CTL_AFE_DL2, 1);

    if (route_hp == ROUTE_HEADPHONE) {
        /* Mute speaker first so switching routes never drives both paths. */
        ctl_set_int(d, CTL_SPEAKER_SW, 0);
        ctl_set_int(d, CTL_HP_VOL, 8);                    /* 0 dB */
        ctl_set_enum(d, CTL_HP_L_SRC, "DAC", 2);          /* left DAC source */
        ctl_set_enum(d, CTL_HP_R_SRC, "DAC", 2);          /* right DAC source */
        ctl_set_int(d, CTL_HP_SW, 1);
    } else {
        ctl_set_int(d, CTL_HP_SW, 0);
        ctl_set_int(d, CTL_LINEOUT_VOL, 8);               /* 8 = 0 dB, before mux/switch */
        ctl_set_enum(d, CTL_LINEOUT_SRC, "Playback", 2);  /* 0 is "Open" (off) */
        ctl_set_int(d, CTL_SPEAKER_SW, 1);                /* DAPM switch also enables GPIO153 amp */
    }
}

static void mute_output_switches(struct audio_device_priv *d)
{
    ctl_set_int(d, CTL_SPEAKER_SW, 0);
    ctl_set_int(d, CTL_HP_SW, 0);
}

static bool desired_hp_for_out(struct stream_out_priv *out, bool extcon_hp)
{
    if ((out->devices & HP_OUT_DEVICES_MASK) != 0) {
        return true;
    }
    return extcon_hp;
}

/* Called with out->lock held. Mixer-only switch when PCM is already open. */
static void update_output_route_locked(struct stream_out_priv *out, bool force_extcon_read)
{
    struct audio_device_priv *d = out->adev;
    bool has_mic = false;
    uint64_t now = monotonic_ms();
    bool extcon_hp;

    if (force_extcon_read || out->last_extcon_ms == 0 ||
        now - out->last_extcon_ms >= EXTCON_POLL_INTERVAL_MS) {
        extcon_hp = read_extcon_headphone(&has_mic);
        out->last_extcon_ms = now;
        out->extcon_hp = extcon_hp;
    } else {
        extcon_hp = out->extcon_hp;
        has_mic = (out->reported_devices == AUDIO_DEVICE_OUT_WIRED_HEADSET);
    }

    bool want_hp = desired_hp_for_out(out, extcon_hp);
    int new_route = want_hp ? ROUTE_HEADPHONE : ROUTE_SPEAKER;
    audio_devices_t eff_dev;
    if (want_hp) {
        if ((out->devices & HP_OUT_DEVICES_MASK) != 0 || has_mic) {
            eff_dev = ((out->devices & HP_OUT_DEVICES_MASK) != 0)
                          ? (out->devices & HP_OUT_DEVICES_MASK)
                          : AUDIO_DEVICE_OUT_WIRED_HEADSET;
            if (eff_dev == HP_OUT_DEVICES_MASK) {
                eff_dev = AUDIO_DEVICE_OUT_WIRED_HEADSET;
            }
        } else {
            eff_dev = AUDIO_DEVICE_OUT_WIRED_HEADPHONE;
        }
    } else {
        eff_dev = AUDIO_DEVICE_OUT_SPEAKER;
    }

    if (out->route_dirty || out->cur_route != new_route || out->pcm == NULL) {
        apply_output_route(d, new_route, false);
        out->cur_route = new_route;
        out->route_dirty = false;
        ALOGI("output route set to %s (devices=0x%x, extcon_hp=%d)",
              new_route == ROUTE_HEADPHONE ? "HEADPHONE" : "SPEAKER",
              (unsigned)out->devices, extcon_hp ? 1 : 0);
    }
    out->reported_devices = eff_dev;
}

static struct pcm_config make_out_pcm_config(void)
{
    struct pcm_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.channels = PCM_OUT_CHANNELS;
    cfg.rate = SAMPLE_RATE;
    cfg.period_size = PERIOD_SIZE;
    cfg.period_count = PERIOD_COUNT;
    cfg.format = PCM_FORMAT_S16_LE;
    return cfg;
}

static struct pcm_config make_in_pcm_config(void)
{
    struct pcm_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.channels = PCM_IN_HW_CHANNELS;
    cfg.rate = SAMPLE_RATE;
    cfg.period_size = PERIOD_SIZE;
    cfg.period_count = PERIOD_COUNT;
    cfg.format = PCM_FORMAT_S16_LE;
    return cfg;
}

static bool open_out_pcm_locked(struct stream_out_priv *out)
{
    if (out->pcm) {
        return true;
    }
    struct pcm_config cfg = make_out_pcm_config();
    update_output_route_locked(out, true);
    struct pcm *pcm = pcm_open(CARD_NUM, PCM_OUT_DEV, PCM_OUT, &cfg);
    if (!pcm || !pcm_is_ready(pcm)) {
        ALOGE("pcm_open(card=%d, dev=%d, OUT) failed: %s",
              CARD_NUM, PCM_OUT_DEV, pcm ? pcm_get_error(pcm) : "no handle");
        if (pcm) {
            pcm_close(pcm);
        }
        out->pcm = NULL;
        out->standby = 1;
        return false;
    }
    out->pcm = pcm;
    out->standby = 0;
    out->frames_since_standby = 0;
    out->route_dirty = false;
    ALOGI("opened pcmC%dD%dp 48000Hz S16_LE stereo period=%u x %u",
          CARD_NUM, PCM_OUT_DEV, out->period_size, PERIOD_COUNT);
    return true;
}

static bool open_in_pcm_locked(struct stream_in_priv *in)
{
    if (in->pcm) {
        return true;
    }
    struct audio_device_priv *d = in->adev;
    apply_mic_route(d, d->mic_mute);

    struct pcm_config cfg = make_in_pcm_config();
    struct pcm *pcm = pcm_open(CARD_NUM, PCM_IN_DEV, PCM_IN, &cfg);
    if (!pcm || !pcm_is_ready(pcm)) {
        ALOGE("pcm_open(card=%d, dev=%d, IN) failed: %s",
              CARD_NUM, PCM_IN_DEV, pcm ? pcm_get_error(pcm) : "no handle");
        if (pcm) {
            pcm_close(pcm);
        }
        in->pcm = NULL;
        in->standby = 1;
        return false;
    }
    in->pcm = pcm;
    in->standby = 0;
    in->frames_since_standby = 0;
    ALOGI("opened pcmC%dD%dc 48000Hz S16_LE 2ch -> %uch",
          CARD_NUM, PCM_IN_DEV, in->out_channels);
    return true;
}

/* ------------------------------------------------------------------------- */
/* Parameter parsing (AudioParameter uses "key=value;key2=value2")            */
/* ------------------------------------------------------------------------- */

static int find_kv_int(const char *kv_pairs, const char *key, long *val_out)
{
    size_t klen;
    const char *p;

    if (!kv_pairs || !key || !val_out) {
        return 0;
    }
    klen = strlen(key);
    p = kv_pairs;
    while (*p) {
        while (*p == ';' || *p == ' ') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
            *val_out = strtol(p + klen + 1, NULL, 0);
            return 1;
        }
        const char *semi = strchr(p, ';');
        if (!semi) {
            break;
        }
        p = semi + 1;
    }
    return 0;
}

static void apply_route_value(struct stream_out_priv *out, audio_devices_t dev)
{
    out->devices = dev;
    out->route_dirty = true;
}

static char *build_params_string(bool is_output, audio_devices_t routing,
                                 uint32_t frame_count, uint32_t sample_rate,
                                 audio_channel_mask_t channels, int input_source)
{
    char buf[512];
    if (is_output) {
        snprintf(buf, sizeof(buf),
                 "routing=%u;frame_count=%u;format=%u;channels=%u;sampling_rate=%u;"
                 "sup_formats=AUDIO_FORMAT_PCM_16_BIT;"
                 "sup_channels=AUDIO_CHANNEL_OUT_STEREO;"
                 "sup_sampling_rates=%u",
                 (unsigned)routing, (unsigned)frame_count, (unsigned)AUDIO_FORMAT_PCM_16_BIT,
                 (unsigned)channels, (unsigned)sample_rate, (unsigned)sample_rate);
    } else {
        snprintf(buf, sizeof(buf),
                 "routing=%u;frame_count=%u;format=%u;channels=%u;sampling_rate=%u;"
                 "input_source=%d;sup_formats=AUDIO_FORMAT_PCM_16_BIT;"
                 "sup_channels=AUDIO_CHANNEL_IN_MONO;sup_sampling_rates=%u",
                 (unsigned)routing, (unsigned)frame_count, (unsigned)AUDIO_FORMAT_PCM_16_BIT,
                 (unsigned)channels, (unsigned)sample_rate, input_source, (unsigned)sample_rate);
    }
    /* Caller owns returned buffer and frees it via free(). */
    return strdup(buf);
}

/* ------------------------------------------------------------------------- */
/* Output stream callbacks                                                   */
/* ------------------------------------------------------------------------- */

static uint32_t out_get_sample_rate(const struct audio_stream *stream)
{
    const struct stream_out_priv *out = (const struct stream_out_priv *)stream;
    return out->sample_rate;
}

static int out_set_sample_rate(struct audio_stream *stream, uint32_t rate)
{
    (void)stream;
    (void)rate;
    return 0; /* fixed hardware rate 48 kHz; policy only advertises 48000 */
}

static size_t out_get_buffer_size(const struct audio_stream *stream)
{
    const struct stream_out_priv *out = (const struct stream_out_priv *)stream;
    return (size_t)out->period_size * PCM_OUT_CHANNELS * sizeof(int16_t);
}

static audio_channel_mask_t out_get_channels(const struct audio_stream *stream)
{
    const struct stream_out_priv *out = (const struct stream_out_priv *)stream;
    return out->channel_mask;
}

static audio_format_t out_get_format(const struct audio_stream *stream)
{
    (void)stream;
    return AUDIO_FORMAT_PCM_16_BIT;
}

static int out_set_format(struct audio_stream *stream, audio_format_t format)
{
    (void)stream;
    (void)format;
    return 0;
}

static int out_standby(struct audio_stream *stream)
{
    struct stream_out_priv *out = (struct stream_out_priv *)stream;
    pthread_mutex_lock(&out->lock);
    if (out->pcm) {
        pcm_stop(out->pcm);
        pcm_close(out->pcm);
        out->pcm = NULL;
    }
    out->standby = 1;
    out->route_dirty = true;
    /* Release DAPM speaker pin during idle so the external GPIO153 amp powers down. */
    mute_output_switches(out_adev(out));
    pthread_mutex_unlock(&out->lock);
    return 0;
}

static int out_dump(const struct audio_stream *stream, int fd)
{
    const struct stream_out_priv *out = (const struct stream_out_priv *)stream;
    dprintf(fd, "  stream out priv=%p handle=%u rate=%u period=%u standby=%d route=%s "
                "devices=0x%x pcm_open=%d frames_total=%llu\n",
            (const void *)out, (unsigned)out->handle, (unsigned)out->sample_rate,
            (unsigned)out->period_size, out->standby,
            out->cur_route == ROUTE_HEADPHONE ? "headphone" : "speaker",
            (unsigned)out->devices, out->pcm ? 1 : 0,
            (unsigned long long)out->frames_written_total);
    return 0;
}

static audio_devices_t out_get_device(const struct audio_stream *stream)
{
    const struct stream_out_priv *out = (const struct stream_out_priv *)stream;
    return out->reported_devices ? out->reported_devices : out->devices;
}

static int out_set_device(struct audio_stream *stream, audio_devices_t device)
{
    struct stream_out_priv *out = (struct stream_out_priv *)stream;
    pthread_mutex_lock(&out->lock);
    apply_route_value(out, device);
    update_output_route_locked(out, true);
    pthread_mutex_unlock(&out->lock);
    return 0;
}

static int out_set_parameters(struct audio_stream *stream, const char *kv_pairs)
{
    struct stream_out_priv *out = (struct stream_out_priv *)stream;
    long v;

    pthread_mutex_lock(&out->lock);
    if (find_kv_int(kv_pairs, AUDIO_PARAMETER_STREAM_ROUTING, &v)) {
        apply_route_value(out, (audio_devices_t)v);
    }
    if (find_kv_int(kv_pairs, AUDIO_PARAMETER_DEVICE_CONNECT, &v)) {
        audio_devices_t dev = (audio_devices_t)v;
        if (dev & (HP_OUT_DEVICES_MASK | AUDIO_DEVICE_OUT_SPEAKER)) {
            apply_route_value(out, (audio_devices_t)(out->devices | (dev & HP_OUT_DEVICES_MASK)));
        }
    }
    if (find_kv_int(kv_pairs, AUDIO_PARAMETER_DEVICE_DISCONNECT, &v)) {
        audio_devices_t dev = (audio_devices_t)v;
        apply_route_value(out, (audio_devices_t)(out->devices & ~(dev & (HP_OUT_DEVICES_MASK | AUDIO_DEVICE_OUT_SPEAKER))));
    }
    out->route_dirty = true;
    update_output_route_locked(out, true);
    pthread_mutex_unlock(&out->lock);
    return 0;
}

static char *out_get_parameters(const struct audio_stream *stream, const char *keys)
{
    struct stream_out_priv *out = (struct stream_out_priv *)stream;
    (void)keys;
    pthread_mutex_lock(&out->lock);
    char *s = build_params_string(true,
                                  out->reported_devices ? out->reported_devices : out->devices,
                                  out->period_size, out->sample_rate,
                                  out->channel_mask, 0);
    pthread_mutex_unlock(&out->lock);
    return s;
}

static int out_add_audio_effect(const struct audio_stream *stream, effect_handle_t effect)
{
    (void)stream;
    (void)effect;
    return 0; /* passthrough */
}

static int out_remove_audio_effect(const struct audio_stream *stream, effect_handle_t effect)
{
    (void)stream;
    (void)effect;
    return 0;
}

static uint32_t out_get_latency(const struct audio_stream_out *stream)
{
    const struct stream_out_priv *out = (const struct stream_out_priv *)stream;
    return (2u * out->period_size * 1000u) / out->sample_rate + 20u;
}

static int out_set_volume(struct audio_stream_out *stream, float left, float right)
{
    struct stream_out_priv *out = (struct stream_out_priv *)stream;
    pthread_mutex_lock(&out->lock);
    out->vol_left = left;
    out->vol_right = right;
    pthread_mutex_unlock(&out->lock);
    return 0; /* AudioFlinger mixer applies track volume in software */
}

static ssize_t out_write(struct audio_stream_out *stream, const void *buffer, size_t bytes)
{
    struct stream_out_priv *out = (struct stream_out_priv *)stream;
    const uint8_t *src = (const uint8_t *)buffer;
    size_t written = 0;

    if (!stream || !buffer) {
        return -EINVAL;
    }
    if (bytes == 0) {
        return 0;
    }

    pthread_mutex_lock(&out->lock);

    /* Periodic extcon check (<= once per 500 ms) switches mixer without closing PCM. */
    update_output_route_locked(out, out->standby || out->pcm == NULL);

    if (!out->pcm && !open_out_pcm_locked(out)) {
        pthread_mutex_unlock(&out->lock);
        return -ENODEV;
    }

    const size_t frame_bytes = PCM_OUT_CHANNELS * sizeof(int16_t);
    const size_t chunk_frames_max = out->period_size; /* 1024 frames per chunk */

    while (written < bytes) {
        size_t rem_frames = (bytes - written) / frame_bytes;
        if (rem_frames == 0) {
            break; /* trailing partial frame (never expected from AudioFlinger) */
        }
        size_t chunk_frames = rem_frames > chunk_frames_max ? chunk_frames_max : rem_frames;

        int ret = pcm_write(out->pcm, (void *)(src + written), chunk_frames * frame_bytes);
        if (ret != 0) {
            unsigned int errs = ++out->err_count;
            if (errs <= 5 || (errs % 256) == 0) {
                ALOGW("pcm_write failed ret=%d (%s) bytes=%u, recovering (err #%u)",
                      ret, pcm_get_error(out->pcm), (unsigned)(chunk_frames * frame_bytes), errs);
            }
            /* DROP + PREPARE resets xrun state; tinyalsa pcm_write auto-prepares on start. */
            pcm_stop(out->pcm);
            pcm_prepare(out->pcm);
            ret = pcm_write(out->pcm, (void *)(src + written), chunk_frames * frame_bytes);
            if (ret != 0) {
                ALOGE("pcm_write retry failed (%d); closing PCM to reopen on next write", ret);
                pcm_stop(out->pcm);
                pcm_close(out->pcm);
                out->pcm = NULL;
                out->standby = 1;
                out->route_dirty = true;
                break;
            }
        }
        written += chunk_frames * frame_bytes;
        out->frames_written_total += chunk_frames;
        out->frames_since_standby += chunk_frames;
    }

    pthread_mutex_unlock(&out->lock);

    if (written == 0 && bytes > 0 && out->pcm == NULL) {
        return -EIO;
    }
    return (ssize_t)written;
}

static int out_get_render_position(const struct audio_stream_out *stream, uint32_t *dsp_frames)
{
    const struct stream_out_priv *out = (const struct stream_out_priv *)stream;
    if (!dsp_frames) {
        return -EINVAL;
    }
    pthread_mutex_lock((pthread_mutex_t *)&out->lock);
    *dsp_frames = (uint32_t)out->frames_since_standby;
    pthread_mutex_unlock((pthread_mutex_t *)&out->lock);
    return 0;
}

static int out_get_next_write_timestamp(const struct audio_stream_out *stream, int64_t *timestamp)
{
    const struct stream_out_priv *out = (const struct stream_out_priv *)stream;
    (void)out;
    if (!timestamp) {
        return -EINVAL;
    }
    struct timespec ts;
    get_monotonic_ts(&ts);
    /* Header specifies microseconds for get_next_write_timestamp. */
    *timestamp = (int64_t)ts.tv_sec * 1000000LL + (int64_t)ts.tv_nsec / 1000LL;
    return 0;
}

static int out_set_callback(struct audio_stream_out *stream, stream_callback_t callback, void *cookie)
{
    (void)stream;
    (void)callback;
    (void)cookie;
    return -ENOSYS; /* blocking writes only; wrapper treats ENOSYS as NOT_SUPPORTED */
}

static int out_get_presentation_position(const struct audio_stream_out *stream,
                                         uint64_t *frames, struct timespec *timestamp)
{
    const struct stream_out_priv *out = (const struct stream_out_priv *)stream;
    if (!frames || !timestamp) {
        return -EINVAL;
    }
    struct timespec ts;
    get_monotonic_ts(&ts);
    pthread_mutex_lock((pthread_mutex_t *)&out->lock);
    *frames = out->frames_written_total;
    pthread_mutex_unlock((pthread_mutex_t *)&out->lock);
    *timestamp = ts;
    return 0;
}

static int out_mmap_start(const struct audio_stream_out *stream)
{
    (void)stream;
    return -ENOSYS;
}

static int out_mmap_stop(const struct audio_stream_out *stream)
{
    (void)stream;
    return -ENOSYS;
}

static int out_create_mmap_buffer(const struct audio_stream_out *stream,
                                  int32_t min_size_frames,
                                  struct audio_mmap_buffer_info *info)
{
    (void)stream;
    (void)min_size_frames;
    (void)info;
    return -ENOSYS;
}

static int out_get_mmap_position(const struct audio_stream_out *stream,
                                 struct audio_mmap_position *position)
{
    (void)stream;
    (void)position;
    return -ENOSYS;
}

static void out_update_source_metadata(struct audio_stream_out *stream,
                                       const struct source_metadata *source_metadata)
{
    (void)stream;
    (void)source_metadata;
}

static int out_set_event_callback(struct audio_stream_out *stream,
                                  stream_event_callback_t callback, void *cookie)
{
    (void)stream;
    (void)callback;
    (void)cookie;
    return -ENOSYS;
}

static void out_update_source_metadata_v7(struct audio_stream_out *stream,
                                          const struct source_metadata_v7 *source_metadata)
{
    (void)stream;
    (void)source_metadata;
}

static int out_get_dual_mono_mode(struct audio_stream_out *stream, audio_dual_mono_mode_t *mode)
{
    (void)stream;
    if (mode) {
        *mode = AUDIO_DUAL_MONO_MODE_OFF;
    }
    return -ENOSYS;
}

static int out_set_dual_mono_mode(struct audio_stream_out *stream, const audio_dual_mono_mode_t mode)
{
    (void)stream;
    (void)mode;
    return -ENOSYS;
}

static int out_get_audio_description_mix_level(struct audio_stream_out *stream, float *leveldB)
{
    (void)stream;
    if (leveldB) {
        *leveldB = 0.0f;
    }
    return -ENOSYS;
}

static int out_set_audio_description_mix_level(struct audio_stream_out *stream, const float leveldB)
{
    (void)stream;
    (void)leveldB;
    return -ENOSYS;
}

static int out_get_playback_rate_parameters(struct audio_stream_out *stream,
                                            audio_playback_rate_t *playbackRate)
{
    (void)stream;
    if (playbackRate) {
        memset(playbackRate, 0, sizeof(*playbackRate));
    }
    return -ENOSYS;
}

static int out_set_playback_rate_parameters(struct audio_stream_out *stream,
                                            const audio_playback_rate_t *playbackRate)
{
    (void)stream;
    (void)playbackRate;
    return -ENOSYS;
}

static int out_set_latency_mode(struct audio_stream_out *stream, audio_latency_mode_t mode)
{
    (void)stream;
    (void)mode;
    return -ENOSYS;
}

static int out_get_recommended_latency_modes(struct audio_stream_out *stream,
                                             audio_latency_mode_t *modes, size_t *num_modes)
{
    (void)stream;
    (void)modes;
    if (num_modes) {
        *num_modes = 0;
    }
    return -ENOSYS;
}

static int out_set_latency_mode_callback(struct audio_stream_out *stream,
                                         stream_latency_mode_callback_t callback, void *cookie)
{
    (void)stream;
    (void)callback;
    (void)cookie;
    return -ENOSYS;
}

/* ------------------------------------------------------------------------- */
/* Input stream callbacks                                                    */
/* ------------------------------------------------------------------------- */

static uint32_t in_get_sample_rate(const struct audio_stream *stream)
{
    const struct stream_in_priv *in = (const struct stream_in_priv *)stream;
    return in->sample_rate;
}

static int in_set_sample_rate(struct audio_stream *stream, uint32_t rate)
{
    (void)stream;
    (void)rate;
    return 0;
}

static size_t in_get_buffer_size(const struct audio_stream *stream)
{
    const struct stream_in_priv *in = (const struct stream_in_priv *)stream;
    return (size_t)in->period_size * in->out_channels * sizeof(int16_t);
}

static audio_channel_mask_t in_get_channels(const struct audio_stream *stream)
{
    const struct stream_in_priv *in = (const struct stream_in_priv *)stream;
    return in->channel_mask;
}

static audio_format_t in_get_format(const struct audio_stream *stream)
{
    (void)stream;
    return AUDIO_FORMAT_PCM_16_BIT;
}

static int in_set_format(struct audio_stream *stream, audio_format_t format)
{
    (void)stream;
    (void)format;
    return 0;
}

static int in_standby(struct audio_stream *stream)
{
    struct stream_in_priv *in = (struct stream_in_priv *)stream;
    pthread_mutex_lock(&in->lock);
    if (in->pcm) {
        pcm_stop(in->pcm);
        pcm_close(in->pcm);
        in->pcm = NULL;
    }
    in->standby = 1;
    /* Turn off Main Mic Switch during idle to power down MICBIAS via DAPM. */
    ctl_set_int(in->adev, CTL_MAIN_MIC_SW, 0);
    pthread_mutex_unlock(&in->lock);
    return 0;
}

static int in_dump(const struct audio_stream *stream, int fd)
{
    const struct stream_in_priv *in = (const struct stream_in_priv *)stream;
    dprintf(fd, "  stream in priv=%p handle=%u rate=%u out_channels=%u standby=%d pcm_open=%d frames_total=%llu\n",
            (const void *)in, (unsigned)in->handle, (unsigned)in->sample_rate,
            (unsigned)in->out_channels, in->standby, in->pcm ? 1 : 0,
            (unsigned long long)in->frames_read_total);
    return 0;
}

static audio_devices_t in_get_device(const struct audio_stream *stream)
{
    const struct stream_in_priv *in = (const struct stream_in_priv *)stream;
    return in->devices;
}

static int in_set_device(struct audio_stream *stream, audio_devices_t device)
{
    struct stream_in_priv *in = (struct stream_in_priv *)stream;
    pthread_mutex_lock(&in->lock);
    if (device & (AUDIO_DEVICE_BIT_IN)) {
        in->devices = device;
    }
    pthread_mutex_unlock(&in->lock);
    return 0;
}

static int in_set_parameters(struct audio_stream *stream, const char *kv_pairs)
{
    struct stream_in_priv *in = (struct stream_in_priv *)stream;
    long v;
    pthread_mutex_lock(&in->lock);
    if (find_kv_int(kv_pairs, AUDIO_PARAMETER_STREAM_ROUTING, &v)) {
        if (v & AUDIO_DEVICE_BIT_IN) {
            in->devices = (audio_devices_t)v;
        }
    }
    if (find_kv_int(kv_pairs, AUDIO_PARAMETER_STREAM_INPUT_SOURCE, &v)) {
        in->source = (audio_source_t)v;
    }
    pthread_mutex_unlock(&in->lock);
    return 0;
}

static char *in_get_parameters(const struct audio_stream *stream, const char *keys)
{
    struct stream_in_priv *in = (struct stream_in_priv *)stream;
    (void)keys;
    pthread_mutex_lock(&in->lock);
    char *s = build_params_string(false, in->devices, in->period_size, in->sample_rate,
                                  in->channel_mask, (int)in->source);
    pthread_mutex_unlock(&in->lock);
    return s;
}

static int in_add_audio_effect(const struct audio_stream *stream, effect_handle_t effect)
{
    (void)stream;
    (void)effect;
    return 0;
}

static int in_remove_audio_effect(const struct audio_stream *stream, effect_handle_t effect)
{
    (void)stream;
    (void)effect;
    return 0;
}

static int in_set_gain(struct audio_stream_in *stream, float gain)
{
    (void)stream;
    (void)gain;
    return 0;
}

static ssize_t in_read(struct audio_stream_in *stream, void *buffer, size_t bytes)
{
    struct stream_in_priv *in = (struct stream_in_priv *)stream;
    if (!stream || !buffer) {
        return -EINVAL;
    }
    if (bytes == 0) {
        return 0;
    }

    int16_t raw_stereo[1024 * PCM_IN_HW_CHANNELS];
    int16_t *dst = (int16_t *)buffer;
    size_t out_frame_bytes = in->out_channels * sizeof(int16_t);
    size_t frames_needed = bytes / out_frame_bytes;
    size_t done = 0;

    if (frames_needed == 0) {
        return 0;
    }

    pthread_mutex_lock(&in->lock);
    if (!in->pcm && !open_in_pcm_locked(in)) {
        pthread_mutex_unlock(&in->lock);
        return -ENODEV;
    }

    while (done < frames_needed) {
        size_t chunk = frames_needed - done;
        if (chunk > 1024) {
            chunk = 1024;
        }

        int ret = pcm_read(in->pcm, raw_stereo, chunk * PCM_IN_HW_CHANNELS * sizeof(int16_t));
        if (ret != 0) {
            unsigned int errs = ++in->err_count;
            if (errs <= 5 || (errs % 256) == 0) {
                ALOGW("pcm_read failed ret=%d, recovering (err #%u)", ret, errs);
            }
            pcm_stop(in->pcm);
            pcm_prepare(in->pcm);
            ret = pcm_read(in->pcm, raw_stereo, chunk * PCM_IN_HW_CHANNELS * sizeof(int16_t));
            if (ret != 0) {
                ALOGE("pcm_read retry failed (%d); closing PCM to reopen on next read", ret);
                pcm_stop(in->pcm);
                pcm_close(in->pcm);
                in->pcm = NULL;
                in->standby = 1;
                break;
            }
        }

        if (in->out_channels == 1) {
            for (size_t i = 0; i < chunk; i++) {
                int32_t l = raw_stereo[2 * i];
                int32_t r = raw_stereo[2 * i + 1];
                dst[done + i] = (int16_t)((l + r) / 2);
            }
        } else {
            memcpy(dst + done * 2, raw_stereo, chunk * 2 * sizeof(int16_t));
        }

        done += chunk;
        in->frames_read_total += chunk;
        in->frames_since_standby += chunk;
    }

    pthread_mutex_unlock(&in->lock);

    size_t produced_bytes = done * out_frame_bytes;
    if (produced_bytes == 0) {
        return -EIO;
    }
    return (ssize_t)produced_bytes;
}

static uint32_t in_get_input_frames_lost(struct audio_stream_in *stream)
{
    (void)stream;
    return 0;
}

static int in_get_capture_position(const struct audio_stream_in *stream,
                                   int64_t *frames, int64_t *time)
{
    const struct stream_in_priv *in = (const struct stream_in_priv *)stream;
    if (!frames || !time) {
        return -EINVAL;
    }
    struct timespec ts;
    get_monotonic_ts(&ts);
    pthread_mutex_lock((pthread_mutex_t *)&in->lock);
    *frames = (int64_t)in->frames_read_total;
    pthread_mutex_unlock((pthread_mutex_t *)&in->lock);
    /* get_capture_position expects CLOCK_MONOTONIC nanoseconds for time. */
    *time = (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
    return 0;
}

static int in_mmap_start(const struct audio_stream_in *stream)
{
    (void)stream;
    return -ENOSYS;
}

static int in_mmap_stop(const struct audio_stream_in *stream)
{
    (void)stream;
    return -ENOSYS;
}

static int in_create_mmap_buffer(const struct audio_stream_in *stream,
                                 int32_t min_size_frames,
                                 struct audio_mmap_buffer_info *info)
{
    (void)stream;
    (void)min_size_frames;
    (void)info;
    return -ENOSYS;
}

static int in_get_mmap_position(const struct audio_stream_in *stream,
                                struct audio_mmap_position *position)
{
    (void)stream;
    (void)position;
    return -ENOSYS;
}

static int in_get_active_microphones(const struct audio_stream_in *stream,
                                     struct audio_microphone_characteristic_t *mic_array,
                                     size_t *mic_count)
{
    (void)stream;
    (void)mic_array;
    if (mic_count) {
        *mic_count = 0;
    }
    return -ENOSYS;
}

static int in_set_microphone_direction(const struct audio_stream_in *stream,
                                       audio_microphone_direction_t direction)
{
    (void)stream;
    (void)direction;
    return -ENOSYS;
}

static int in_set_microphone_field_dimension(const struct audio_stream_in *stream, float zoom)
{
    (void)stream;
    (void)zoom;
    return -ENOSYS;
}

static void in_update_sink_metadata(struct audio_stream_in *stream,
                                    const struct sink_metadata *sink_metadata)
{
    (void)stream;
    (void)sink_metadata;
}

static void in_update_sink_metadata_v7(struct audio_stream_in *stream,
                                       const struct sink_metadata_v7 *sink_metadata)
{
    (void)stream;
    (void)sink_metadata;
}

/* ------------------------------------------------------------------------- */
/* Device callbacks                                                          */
/* ------------------------------------------------------------------------- */

static int adev_close(struct hw_device_t *device)
{
    struct audio_device_priv *d = (struct audio_device_priv *)device;
    if (!d) {
        return 0;
    }
    pthread_mutex_lock(&d->lock);
    if (d->mixer) {
        mixer_close(d->mixer);
        d->mixer = NULL;
    }
    pthread_mutex_unlock(&d->lock);
    pthread_mutex_destroy(&d->lock);
    free(d);
    return 0;
}

static int adev_init_check(const struct audio_hw_device *dev)
{
    (void)dev;
    if (access("/dev/snd/controlC0", R_OK | W_OK) != 0) {
        ALOGW("/dev/snd/controlC0 not accessible at init_check (%d); deferring to stream open", errno);
        /* Do not fail module bring-up solely on early node timing. */
    }
    return 0;
}

static int adev_set_voice_volume(struct audio_hw_device *dev, float volume)
{
    struct audio_device_priv *d = dev_priv(dev);
    pthread_mutex_lock(&d->lock);
    d->voice_volume = volume;
    pthread_mutex_unlock(&d->lock);
    return 0;
}

static int adev_set_master_volume(struct audio_hw_device *dev, float volume)
{
    struct audio_device_priv *d = dev_priv(dev);
    pthread_mutex_lock(&d->lock);
    d->master_volume = volume;
    pthread_mutex_unlock(&d->lock);
    return -ENOSYS; /* let AudioFlinger apply master volume in software */
}

static int adev_get_master_volume(struct audio_hw_device *dev, float *volume)
{
    struct audio_device_priv *d = dev_priv(dev);
    if (volume) {
        *volume = d->master_volume;
    }
    return -ENOSYS;
}

static int adev_set_mode(struct audio_hw_device *dev, audio_mode_t mode)
{
    struct audio_device_priv *d = dev_priv(dev);
    pthread_mutex_lock(&d->lock);
    d->mode = mode;
    pthread_mutex_unlock(&d->lock);
    return 0;
}

static int adev_set_mic_mute(struct audio_hw_device *dev, bool state)
{
    struct audio_device_priv *d = dev_priv(dev);
    pthread_mutex_lock(&d->lock);
    d->mic_mute = state;
    pthread_mutex_unlock(&d->lock);
    ctl_set_int(d, CTL_MAIN_MIC_SW, state ? 0 : 1);
    return 0;
}

static int adev_get_mic_mute(const struct audio_hw_device *dev, bool *state)
{
    const struct audio_device_priv *d = dev_priv(dev);
    if (!state) {
        return -EINVAL;
    }
    *state = d->mic_mute;
    return 0;
}

static int adev_set_master_mute(struct audio_hw_device *dev, bool mute)
{
    struct audio_device_priv *d = dev_priv(dev);
    pthread_mutex_lock(&d->lock);
    d->master_mute = mute;
    pthread_mutex_unlock(&d->lock);
    return -ENOSYS; /* software mixer emulates master mute */
}

static int adev_get_master_mute(struct audio_hw_device *dev, bool *mute)
{
    const struct audio_device_priv *d = dev_priv(dev);
    if (mute) {
        *mute = d->master_mute;
    }
    return -ENOSYS;
}

static int adev_set_parameters(struct audio_hw_device *dev, const char *kv_pairs)
{
    struct audio_device_priv *d = dev_priv(dev);
    long v;
    bool changed = false;

    pthread_mutex_lock(&d->lock);
    if (find_kv_int(kv_pairs, AUDIO_PARAMETER_STREAM_ROUTING, &v)) {
        d->last_routing = (audio_devices_t)v;
        changed = true;
    }
    if (find_kv_int(kv_pairs, AUDIO_PARAMETER_DEVICE_CONNECT, &v)) {
        d->last_routing = (audio_devices_t)v;
        changed = true;
    }
    if (find_kv_int(kv_pairs, AUDIO_PARAMETER_DEVICE_DISCONNECT, &v)) {
        audio_devices_t disc = (audio_devices_t)v;
        if ((d->last_routing & disc) != 0) {
            d->last_routing = (audio_devices_t)(d->last_routing & ~disc);
            if ((d->last_routing & HP_OUT_DEVICES_MASK) == 0) {
                d->last_routing = (audio_devices_t)(d->last_routing | AUDIO_DEVICE_OUT_SPEAKER);
            }
            changed = true;
        }
    }
    pthread_mutex_unlock(&d->lock);

    (void)changed;
    return 0;
}

static char *adev_get_parameters(const struct audio_hw_device *dev, const char *keys)
{
    const struct audio_device_priv *d = dev_priv(dev);
    (void)keys;
    char buf[256];
    snprintf(buf, sizeof(buf), "routing=%u;frame_count=%u;format=%u;sampling_rate=%u;"
             "sup_formats=AUDIO_FORMAT_PCM_16_BIT;sup_sampling_rates=48000",
             (unsigned)d->last_routing, (unsigned)PERIOD_SIZE,
             (unsigned)AUDIO_FORMAT_PCM_16_BIT, (unsigned)SAMPLE_RATE);
    return strdup(buf);
}

static size_t adev_get_input_buffer_size(const struct audio_hw_device *dev,
                                         const struct audio_config *config)
{
    (void)dev;
    uint32_t frames = PERIOD_SIZE;
    uint32_t ch = 1;
    if (config) {
        if (config->frame_count > 0 && config->frame_count <= 65536) {
            frames = (uint32_t)config->frame_count;
        }
        if (config->channel_mask != 0 &&
            audio_channel_count_from_in_mask(config->channel_mask) == 2) {
            ch = 2;
        }
    }
    return (size_t)frames * ch * sizeof(int16_t);
}

static int adev_open_output_stream(struct audio_hw_device *dev,
                                   audio_io_handle_t handle,
                                   audio_devices_t devices,
                                   audio_output_flags_t flags,
                                   struct audio_config *config,
                                   struct audio_stream_out **stream_out,
                                   const char *address)
{
    struct audio_device_priv *d = dev_priv(dev);
    struct stream_out_priv *out;

    if (!stream_out) {
        return -EINVAL;
    }
    *stream_out = NULL;
    if (!config) {
        return -EINVAL;
    }

    /* Force policy config to our verified hardware format/rate/mask. */
    config->sample_rate = SAMPLE_RATE;
    config->channel_mask = AUDIO_CHANNEL_OUT_STEREO;
    config->format = AUDIO_FORMAT_PCM_16_BIT;
    config->frame_count = PERIOD_SIZE;

    out = (struct stream_out_priv *)calloc(1, sizeof(*out));
    if (!out) {
        return -ENOMEM;
    }
    if (pthread_mutex_init(&out->lock, NULL) != 0) {
        free(out);
        return -ENOMEM;
    }

    out->adev = d;
    out->pcm = NULL;
    out->handle = handle;
    out->flags = flags;
    out->devices = devices;
    out->reported_devices = devices ? devices : AUDIO_DEVICE_OUT_SPEAKER;
    out->channel_mask = AUDIO_CHANNEL_OUT_STEREO;
    out->sample_rate = SAMPLE_RATE;
    out->period_size = PERIOD_SIZE;
    out->standby = 1;
    out->cur_route = ROUTE_SPEAKER;
    out->route_dirty = true;
    out->vol_left = 1.0f;
    out->vol_right = 1.0f;
    /* Keep out->devices as pure policy-requested mask; extcon handled separately. */
    out->extcon_hp = read_extcon_headphone(NULL);

    struct audio_stream_out *s = &out->stream;
    memset(s, 0, sizeof(*s));
    s->common.get_sample_rate = out_get_sample_rate;
    s->common.set_sample_rate = out_set_sample_rate;
    s->common.get_buffer_size = out_get_buffer_size;
    s->common.get_channels = out_get_channels;
    s->common.get_format = out_get_format;
    s->common.set_format = out_set_format;
    s->common.standby = out_standby;
    s->common.dump = out_dump;
    s->common.get_device = out_get_device;
    s->common.set_device = out_set_device;
    s->common.set_parameters = out_set_parameters;
    s->common.get_parameters = out_get_parameters;
    s->common.add_audio_effect = out_add_audio_effect;
    s->common.remove_audio_effect = out_remove_audio_effect;
    s->get_latency = out_get_latency;
    s->set_volume = out_set_volume;
    s->write = out_write;
    s->get_render_position = out_get_render_position;
    s->get_next_write_timestamp = out_get_next_write_timestamp;
    s->set_callback = out_set_callback;
    /* pause/resume/drain/flush intentionally left NULL: HIDL wrapper NULL-checks
     * all four and keeps supportsDrain/supportsPauseAndResume false for primary. */
    s->pause = NULL;
    s->resume = NULL;
    s->drain = NULL;
    s->flush = NULL;
    s->get_presentation_position = out_get_presentation_position;
    s->start = out_mmap_start;
    s->stop = out_mmap_stop;
    s->create_mmap_buffer = out_create_mmap_buffer;
    s->get_mmap_position = out_get_mmap_position;
    s->update_source_metadata = out_update_source_metadata;
    s->set_event_callback = out_set_event_callback;
    s->update_source_metadata_v7 = out_update_source_metadata_v7;
    s->get_dual_mono_mode = out_get_dual_mono_mode;
    s->set_dual_mono_mode = out_set_dual_mono_mode;
    s->get_audio_description_mix_level = out_get_audio_description_mix_level;
    s->set_audio_description_mix_level = out_set_audio_description_mix_level;
    s->get_playback_rate_parameters = out_get_playback_rate_parameters;
    s->set_playback_rate_parameters = out_set_playback_rate_parameters;
    s->set_latency_mode = out_set_latency_mode;
    s->get_recommended_latency_modes = out_get_recommended_latency_modes;
    s->set_latency_mode_callback = out_set_latency_mode_callback;

    pthread_mutex_lock(&out->lock);
    /* Apply mixer route before opening PCM so backend DAIs are connected. */
    update_output_route_locked(out, true);
    if (!open_out_pcm_locked(out)) {
        ALOGW("output PCM deferred to first write after initial open failure");
    }
    pthread_mutex_unlock(&out->lock);

    *stream_out = s;
    ALOGI("open_output_stream handle=%u devices=0x%x flags=0x%x addr=%s",
          (unsigned)handle, (unsigned)devices, (unsigned)flags,
          address ? address : "");
    return 0;
}

static void adev_close_output_stream(struct audio_hw_device *dev,
                                     struct audio_stream_out *stream_out)
{
    (void)dev;
    if (!stream_out) {
        return;
    }
    struct stream_out_priv *out = (struct stream_out_priv *)stream_out;
    pthread_mutex_lock(&out->lock);
    if (out->pcm) {
        pcm_stop(out->pcm);
        pcm_close(out->pcm);
        out->pcm = NULL;
    }
    pthread_mutex_unlock(&out->lock);
    mute_output_switches(out->adev);
    pthread_mutex_destroy(&out->lock);
    free(out);
}

static int adev_open_input_stream(struct audio_hw_device *dev,
                                  audio_io_handle_t handle,
                                  audio_devices_t devices,
                                  struct audio_config *config,
                                  struct audio_stream_in **stream_in,
                                  audio_input_flags_t flags,
                                  const char *address,
                                  audio_source_t source)
{
    struct audio_device_priv *d = dev_priv(dev);
    struct stream_in_priv *in;

    if (!stream_in) {
        return -EINVAL;
    }
    *stream_in = NULL;
    if (!config) {
        return -EINVAL;
    }

    uint32_t req_channels = audio_channel_count_from_in_mask(config->channel_mask);
    if (req_channels != 2) {
        req_channels = 1;
    }

    config->sample_rate = SAMPLE_RATE;
    config->channel_mask = (req_channels == 2) ? AUDIO_CHANNEL_IN_STEREO : AUDIO_CHANNEL_IN_MONO;
    config->format = AUDIO_FORMAT_PCM_16_BIT;
    config->frame_count = PERIOD_SIZE;

    in = (struct stream_in_priv *)calloc(1, sizeof(*in));
    if (!in) {
        return -ENOMEM;
    }
    if (pthread_mutex_init(&in->lock, NULL) != 0) {
        free(in);
        return -ENOMEM;
    }

    in->adev = d;
    in->pcm = NULL;
    in->handle = handle;
    in->flags = flags;
    in->devices = (devices & AUDIO_DEVICE_BIT_IN) ? devices : AUDIO_DEVICE_IN_BUILTIN_MIC;
    in->channel_mask = config->channel_mask;
    in->source = source;
    in->out_channels = req_channels;
    in->sample_rate = SAMPLE_RATE;
    in->period_size = PERIOD_SIZE;
    in->standby = 1;

    struct audio_stream_in *s = &in->stream;
    memset(s, 0, sizeof(*s));
    s->common.get_sample_rate = in_get_sample_rate;
    s->common.set_sample_rate = in_set_sample_rate;
    s->common.get_buffer_size = in_get_buffer_size;
    s->common.get_channels = in_get_channels;
    s->common.get_format = in_get_format;
    s->common.set_format = in_set_format;
    s->common.standby = in_standby;
    s->common.dump = in_dump;
    s->common.get_device = in_get_device;
    s->common.set_device = in_set_device;
    s->common.set_parameters = in_set_parameters;
    s->common.get_parameters = in_get_parameters;
    s->common.add_audio_effect = in_add_audio_effect;
    s->common.remove_audio_effect = in_remove_audio_effect;
    s->set_gain = in_set_gain;
    s->read = in_read;
    s->get_input_frames_lost = in_get_input_frames_lost;
    s->get_capture_position = in_get_capture_position;
    s->start = in_mmap_start;
    s->stop = in_mmap_stop;
    s->create_mmap_buffer = in_create_mmap_buffer;
    s->get_mmap_position = in_get_mmap_position;
    s->get_active_microphones = in_get_active_microphones;
    s->set_microphone_direction = in_set_microphone_direction;
    s->set_microphone_field_dimension = in_set_microphone_field_dimension;
    s->update_sink_metadata = in_update_sink_metadata;
    s->update_sink_metadata_v7 = in_update_sink_metadata_v7;

    pthread_mutex_lock(&in->lock);
    if (!open_in_pcm_locked(in)) {
        ALOGW("input PCM deferred to first read after initial open failure");
    }
    pthread_mutex_unlock(&in->lock);

    *stream_in = s;
    ALOGI("open_input_stream handle=%u devices=0x%x source=%d out_ch=%u addr=%s",
          (unsigned)handle, (unsigned)devices, (int)source, in->out_channels,
          address ? address : "");
    return 0;
}

static void adev_close_input_stream(struct audio_hw_device *dev,
                                    struct audio_stream_in *stream_in)
{
    (void)dev;
    if (!stream_in) {
        return;
    }
    struct stream_in_priv *in = (struct stream_in_priv *)stream_in;
    pthread_mutex_lock(&in->lock);
    if (in->pcm) {
        pcm_stop(in->pcm);
        pcm_close(in->pcm);
        in->pcm = NULL;
    }
    pthread_mutex_unlock(&in->lock);
    ctl_set_int(in->adev, CTL_MAIN_MIC_SW, 0);
    pthread_mutex_destroy(&in->lock);
    free(in);
}

static int adev_get_microphones(const struct audio_hw_device *dev,
                                struct audio_microphone_characteristic_t *mic_array,
                                size_t *mic_count)
{
    (void)dev;
    (void)mic_array;
    if (mic_count) {
        *mic_count = 0;
    }
    return -ENOSYS;
}

static int adev_dump(const struct audio_hw_device *dev, int fd)
{
    const struct audio_device_priv *d = dev_priv(dev);
    dprintf(fd, "Dandelion ALSA audio HAL: card=%d out=pcmC%dD%dp in=pcmC%dD%dc rate=%u period=%u mic_mute=%d mixer=%p\n",
            CARD_NUM, CARD_NUM, PCM_OUT_DEV, CARD_NUM, PCM_IN_DEV,
            (unsigned)SAMPLE_RATE, (unsigned)PERIOD_SIZE, d->mic_mute ? 1 : 0, (void *)d->mixer);
    return 0;
}

static int adev_create_audio_patch(struct audio_hw_device *dev,
                                   unsigned int num_sources,
                                   const struct audio_port_config *sources,
                                   unsigned int num_sinks,
                                   const struct audio_port_config *sinks,
                                   audio_patch_handle_t *handle)
{
    (void)dev; (void)num_sources; (void)sources;
    (void)num_sinks; (void)sinks; (void)handle;
    return -ENOSYS;
}

static int adev_release_audio_patch(struct audio_hw_device *dev, audio_patch_handle_t handle)
{
    (void)dev; (void)handle;
    return -ENOSYS;
}

static int adev_get_audio_port(struct audio_hw_device *dev, struct audio_port *port)
{
    (void)dev; (void)port;
    return -ENOSYS;
}

static int adev_set_audio_port_config(struct audio_hw_device *dev, const struct audio_port_config *config)
{
    (void)dev; (void)config;
    return -ENOSYS;
}

static int adev_add_device_effect(struct audio_hw_device *dev, audio_port_handle_t device, effect_handle_t effect)
{
    (void)dev; (void)device; (void)effect;
    return -ENOSYS;
}

static int adev_remove_device_effect(struct audio_hw_device *dev, audio_port_handle_t device, effect_handle_t effect)
{
    (void)dev; (void)device; (void)effect;
    return -ENOSYS;
}

static int adev_get_audio_port_v7(struct audio_hw_device *dev, struct audio_port_v7 *port)
{
    (void)dev; (void)port;
    return -ENOSYS;
}

static int adev_set_device_connected_state_v7(struct audio_hw_device *dev,
                                              struct audio_port_v7 *port,
                                              bool connected)
{
    (void)dev; (void)port; (void)connected;
    return -ENOSYS;
}

/* ------------------------------------------------------------------------- */
/* Module open & HMI                                                         */
/* ------------------------------------------------------------------------- */

static int adev_open(const struct hw_module_t *module, const char *name,
                     struct hw_device_t **device)
{
    struct audio_device_priv *d;
    struct audio_hw_device *hw_dev;

    if (!module || !device || !name) {
        return -EINVAL;
    }
    if (strcmp(name, AUDIO_HARDWARE_INTERFACE) != 0) {
        ALOGE("unsupported audio HAL interface '%s' (expected '%s')",
              name, AUDIO_HARDWARE_INTERFACE);
        return -EINVAL;
    }

    d = (struct audio_device_priv *)calloc(1, sizeof(*d));
    if (!d) {
        return -ENOMEM;
    }
    if (pthread_mutex_init(&d->lock, NULL) != 0) {
        free(d);
        return -ENOMEM;
    }

    d->mixer = mixer_open(CARD_NUM);
    if (!d->mixer) {
        ALOGW("initial mixer_open(%d) failed; retry lazily on routing", CARD_NUM);
    }
    d->mic_mute = false;
    d->master_mute = false;
    d->voice_volume = 1.0f;
    d->master_volume = 1.0f;
    d->mode = AUDIO_MODE_NORMAL;
    d->last_routing = AUDIO_DEVICE_OUT_SPEAKER;

    hw_dev = &d->hw_dev;
    memset(hw_dev, 0, sizeof(*hw_dev));
    hw_dev->common.tag = HARDWARE_DEVICE_TAG;
    /* 2.0 matches AOSP primary stub and keeps HIDL wrapper on legacy routing set_parameters. */
    hw_dev->common.version = AUDIO_DEVICE_API_VERSION_2_0;
    hw_dev->common.module = (struct hw_module_t *)module;
    hw_dev->common.close = adev_close;

    hw_dev->get_supported_devices = NULL; /* not used for API version 2.0 */
    hw_dev->init_check = adev_init_check;
    hw_dev->set_voice_volume = adev_set_voice_volume;
    hw_dev->set_master_volume = adev_set_master_volume;
    hw_dev->get_master_volume = adev_get_master_volume;
    hw_dev->set_mode = adev_set_mode;
    hw_dev->set_mic_mute = adev_set_mic_mute;
    hw_dev->get_mic_mute = adev_get_mic_mute;
    hw_dev->set_parameters = adev_set_parameters;
    hw_dev->get_parameters = adev_get_parameters;
    hw_dev->get_input_buffer_size = adev_get_input_buffer_size;
    hw_dev->open_output_stream = adev_open_output_stream;
    hw_dev->close_output_stream = adev_close_output_stream;
    hw_dev->open_input_stream = adev_open_input_stream;
    hw_dev->close_input_stream = adev_close_input_stream;
    hw_dev->get_microphones = adev_get_microphones;
    hw_dev->dump = adev_dump;
    hw_dev->set_master_mute = adev_set_master_mute;
    hw_dev->get_master_mute = adev_get_master_mute;
    hw_dev->create_audio_patch = adev_create_audio_patch;
    hw_dev->release_audio_patch = adev_release_audio_patch;
    hw_dev->get_audio_port = adev_get_audio_port;
    hw_dev->set_audio_port_config = adev_set_audio_port_config;
    hw_dev->add_device_effect = adev_add_device_effect;
    hw_dev->remove_device_effect = adev_remove_device_effect;
    hw_dev->get_audio_port_v7 = adev_get_audio_port_v7;
    hw_dev->set_device_connected_state_v7 = adev_set_device_connected_state_v7;

    *device = &hw_dev->common;
    ALOGI("adev_open('%s') OK (32-bit ALSA HAL for dandelion)", name);
    return 0;
}

static struct hw_module_methods_t hal_module_methods = {
    .open = adev_open,
};

__attribute__((visibility("default")))
struct hw_module_t HAL_MODULE_INFO_SYM = {
    .tag = HARDWARE_MODULE_TAG,
    .module_api_version = AUDIO_MODULE_API_VERSION_CURRENT,
    .hal_api_version = HARDWARE_HAL_API_VERSION,
    .id = AUDIO_HARDWARE_MODULE_ID,
    .name = "Dandelion ALSA Audio HAL",
    .author = "The Android Open Source Project",
    .methods = &hal_module_methods,
    .dso = NULL,
    .reserved = {0},
};

/* Export both the preprocessor-macro symbol HMI and literal HAL_MODULE_INFO_SYM. */
__asm__(".globl HAL_MODULE_INFO_SYM\n\t.set HAL_MODULE_INFO_SYM, "
        HAL_MODULE_INFO_SYM_AS_STR "\n");
