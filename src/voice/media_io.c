#include "media_io.h"
#include "aec.h"
#include "audio_devices.h"
#include "noise_suppress.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __ANDROID__
#include "android_audio.h"

#include <aroma_android.h>
#include <opus.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#include <unistd.h>

#define ANDROID_CAPTURE_RATE 16000
#define ANDROID_CAPTURE_SAMPLES 320
#define ANDROID_PLAY_RATE 48000
#define ANDROID_PLAY_SAMPLES 960
#define ANDROID_PACKET_MAX 120
#define ANDROID_MAX_DECODERS 16
#define ANDROID_DECODER_TIMEOUT_MS 700

typedef struct AndroidDecoderSlot {
    int uid;
    OpusDecoder *decoder;
    int level;
    uint64_t last_seen_ms;
} AndroidDecoderSlot;

struct MediaIo {
    AromaWebRtc *rtc;
    pthread_mutex_t lock;
    atomic_bool running;
    bool muted;
    bool deafened;
    bool camera_enabled;
    bool has_audio_device;
    int local_audio_level;
    AndroidRecorder *recorder;
    OpusEncoder *encoder;
    pthread_t capture_thread;
    pthread_t playback_thread;
    bool capture_started;
    bool playback_started;
    AndroidDecoderSlot decoders[ANDROID_MAX_DECODERS];
};

static uint64_t media_monotonic_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static int media_pcm_level(const int16_t *pcm, size_t samples)
{
    if (!pcm || samples == 0)
        return 0;
    double sum = 0.0;
    for (size_t i = 0; i < samples; ++i) {
        double s = (double)pcm[i] / 32768.0;
        sum += s * s;
    }
    double rms = sqrt(sum / (double)samples);
    int level = (int)(rms * 350.0);
    if (level > 100)
        level = 100;
    if (level < 0)
        level = 0;
    return level;
}

static void *android_capture_main(void *arg)
{
    MediaIo *io = (MediaIo *)arg;
    int16_t pcm[ANDROID_CAPTURE_SAMPLES];
    uint8_t packet[ANDROID_PACKET_MAX];
    NoiseSuppressor *ns = ns_create(ANDROID_CAPTURE_RATE);
    Aec *aec = aec_create(ANDROID_CAPTURE_RATE);
    while (atomic_load_explicit(&io->running, memory_order_acquire)) {
        size_t got = io->recorder
                         ? android_recorder_read(io->recorder, pcm,
                                                 ANDROID_CAPTURE_SAMPLES, 50)
                         : 0;
        if (got < ANDROID_CAPTURE_SAMPLES)
            continue;
        aec_process(aec, pcm, ANDROID_CAPTURE_SAMPLES);
        ns_process(ns, pcm, ANDROID_CAPTURE_SAMPLES);
        pthread_mutex_lock(&io->lock);
        bool muted = io->muted;
        pthread_mutex_unlock(&io->lock);
        int level = muted ? 0 : media_pcm_level(pcm, ANDROID_CAPTURE_SAMPLES);
        pthread_mutex_lock(&io->lock);
        io->local_audio_level = level;
        pthread_mutex_unlock(&io->lock);
        if (muted || !io->encoder)
            continue;
        int len = opus_encode(io->encoder, pcm, ANDROID_CAPTURE_SAMPLES,
                              packet, (int)sizeof(packet));
        if (len > 0 && len <= ANDROID_PACKET_MAX)
            (void)aroma_webrtc_push_audio_opus(io->rtc, packet, (size_t)len,
                                               20);
    }
    aec_destroy(aec);
    ns_destroy(ns);
    pthread_mutex_lock(&io->lock);
    io->local_audio_level = 0;
    pthread_mutex_unlock(&io->lock);
    return NULL;
}

static OpusDecoder *android_decoder_for(MediaIo *io, int uid)
{
    if (!io || uid <= 0)
        return NULL;
    uint64_t now = media_monotonic_ms();
    pthread_mutex_lock(&io->lock);
    int slot = -1;
    int free_slot = -1;
    int oldest_slot = -1;
    for (int i = 0; i < ANDROID_MAX_DECODERS; ++i) {
        AndroidDecoderSlot *s = &io->decoders[i];
        if (s->decoder && s->uid == uid) {
            slot = i;
            break;
        }
        if (!s->decoder && free_slot < 0)
            free_slot = i;
        if (s->decoder &&
            (oldest_slot < 0 ||
             s->last_seen_ms < io->decoders[oldest_slot].last_seen_ms))
            oldest_slot = i;
    }
    if (slot < 0)
        slot = free_slot >= 0 ? free_slot : oldest_slot;
    if (slot < 0) {
        pthread_mutex_unlock(&io->lock);
        return NULL;
    }
    AndroidDecoderSlot *s = &io->decoders[slot];
    if (s->decoder && s->uid != uid) {
        opus_decoder_destroy(s->decoder);
        s->decoder = NULL;
    }
    if (!s->decoder) {
        int err = 0;
        s->decoder = opus_decoder_create(ANDROID_PLAY_RATE, 1, &err);
        if (!s->decoder || err != OPUS_OK) {
            if (s->decoder) {
                opus_decoder_destroy(s->decoder);
                s->decoder = NULL;
            }
            s->uid = 0;
            s->level = 0;
            s->last_seen_ms = 0;
            pthread_mutex_unlock(&io->lock);
            return NULL;
        }
        s->uid = uid;
        s->level = 0;
        s->last_seen_ms = now;
    }
    OpusDecoder *decoder = s->decoder;
    pthread_mutex_unlock(&io->lock);
    return decoder;
}

static void *android_playback_main(void *arg)
{
    MediaIo *io = (MediaIo *)arg;
    bool output_open = android_audio_output_open(ANDROID_PLAY_RATE, 1);
    int16_t mix[ANDROID_PLAY_SAMPLES];
    uint8_t packet[ANDROID_PACKET_MAX];
    while (atomic_load_explicit(&io->running, memory_order_acquire)) {
        memset(mix, 0, sizeof(mix));
        int mixed_frames = 0;
        int packets = 0;
        for (int k = 0; k < 4; ++k) {
            int uid = 0;
            int len = aroma_webrtc_pop_audio_opus(io->rtc, &uid, packet,
                                                  sizeof(packet));
            if (len <= 0)
                break;
            OpusDecoder *decoder = android_decoder_for(io, uid);
            if (!decoder)
                continue;
            int16_t pcm[ANDROID_PLAY_SAMPLES];
            int n = opus_decode(decoder, packet, len, pcm,
                                ANDROID_PLAY_SAMPLES, 0);
            if (n <= 0)
                continue;
            if (n > ANDROID_PLAY_SAMPLES)
                n = ANDROID_PLAY_SAMPLES;
            for (int i = 0; i < n; ++i) {
                int v = (int)mix[i] + (int)pcm[i];
                if (v > 32767)
                    v = 32767;
                if (v < -32768)
                    v = -32768;
                mix[i] = (int16_t)v;
            }
            if (n > mixed_frames)
                mixed_frames = n;
            int level = media_pcm_level(pcm, (size_t)n);
            uint64_t now = media_monotonic_ms();
            pthread_mutex_lock(&io->lock);
            for (int i = 0; i < ANDROID_MAX_DECODERS; ++i) {
                if (io->decoders[i].decoder && io->decoders[i].uid == uid) {
                    io->decoders[i].level = level;
                    io->decoders[i].last_seen_ms = now;
                    break;
                }
            }
            pthread_mutex_unlock(&io->lock);
            ++packets;
        }
        pthread_mutex_lock(&io->lock);
        bool deafened = io->deafened;
        pthread_mutex_unlock(&io->lock);
        if (output_open && packets > 0 && mixed_frames > 0 && !deafened)
        {
            aec_far_end(mix, (size_t)mixed_frames);
            android_audio_output_write(mix, (size_t)mixed_frames);
        }
        struct timespec ts = { 0, 10 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    if (output_open)
        android_audio_output_close();
    pthread_mutex_lock(&io->lock);
    for (int i = 0; i < ANDROID_MAX_DECODERS; ++i) {
        if (io->decoders[i].decoder) {
            opus_decoder_destroy(io->decoders[i].decoder);
            io->decoders[i].decoder = NULL;
        }
        io->decoders[i].uid = 0;
        io->decoders[i].level = 0;
        io->decoders[i].last_seen_ms = 0;
    }
    pthread_mutex_unlock(&io->lock);
    return NULL;
}

MediaIo *media_io_create(AromaWebRtc *rtc)
{
    MediaIo *io = calloc(1, sizeof(*io));
    if (!io)
        return NULL;
    io->rtc = rtc;
    pthread_mutex_init(&io->lock, NULL);
    atomic_init(&io->running, false);
    return io;
}

void media_io_destroy(MediaIo *io)
{
    if (!io)
        return;
    media_io_stop(io);
    pthread_mutex_destroy(&io->lock);
    free(io);
}

void media_io_start(MediaIo *io)
{
    if (!io)
        return;
    bool expected = false;
    if (!atomic_compare_exchange_strong(&io->running, &expected, true))
        return;
    pthread_mutex_lock(&io->lock);
    io->muted = false;
    io->deafened = false;
    io->camera_enabled = false;
    io->local_audio_level = 0;
    pthread_mutex_unlock(&io->lock);

    int err = 0;
    io->encoder = opus_encoder_create(ANDROID_CAPTURE_RATE, 1,
                                      OPUS_APPLICATION_VOIP, &err);
    if (io->encoder && err == OPUS_OK) {
        opus_encoder_ctl(io->encoder, OPUS_SET_BITRATE(24000));
        opus_encoder_ctl(io->encoder, OPUS_SET_COMPLEXITY(5));
        opus_encoder_ctl(io->encoder, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
    } else {
        if (io->encoder) {
            opus_encoder_destroy(io->encoder);
            io->encoder = NULL;
        }
    }

    io->recorder = android_recorder_open(ANDROID_CAPTURE_RATE);
    io->has_audio_device = io->recorder != NULL;
    io->capture_started = false;
    if (io->recorder && io->encoder) {
        if (pthread_create(&io->capture_thread, NULL, android_capture_main,
                           io) == 0)
            io->capture_started = true;
    }
    if (!io->capture_started) {
        if (io->recorder) {
            android_recorder_close(io->recorder);
            io->recorder = NULL;
        }
        if (io->encoder) {
            opus_encoder_destroy(io->encoder);
            io->encoder = NULL;
        }
        io->has_audio_device = false;
    }

    io->playback_started = false;
    if (pthread_create(&io->playback_thread, NULL, android_playback_main,
                       io) == 0)
        io->playback_started = true;
    if (!io->capture_started && !io->playback_started)
        atomic_store(&io->running, false);
}

void media_io_stop(MediaIo *io)
{
    if (!io)
        return;
    atomic_store_explicit(&io->running, false, memory_order_release);
    if (io->capture_started) {
        pthread_join(io->capture_thread, NULL);
        io->capture_started = false;
    }
    if (io->playback_started) {
        pthread_join(io->playback_thread, NULL);
        io->playback_started = false;
    }
    if (io->recorder) {
        android_recorder_close(io->recorder);
        io->recorder = NULL;
    }
    if (io->encoder) {
        opus_encoder_destroy(io->encoder);
        io->encoder = NULL;
    }
    io->has_audio_device = false;
    pthread_mutex_lock(&io->lock);
    io->local_audio_level = 0;
    io->muted = false;
    io->deafened = false;
    io->camera_enabled = false;
    pthread_mutex_unlock(&io->lock);
}

void media_io_set_muted(MediaIo *io, bool muted)
{
    if (!io)
        return;
    pthread_mutex_lock(&io->lock);
    io->muted = muted;
    if (muted)
        io->local_audio_level = 0;
    pthread_mutex_unlock(&io->lock);
}

void media_io_set_deafened(MediaIo *io, bool deafened)
{
    if (!io)
        return;
    pthread_mutex_lock(&io->lock);
    io->deafened = deafened;
    pthread_mutex_unlock(&io->lock);
    if (deafened)
        android_audio_output_flush();
}

bool media_io_set_camera_enabled(MediaIo *io, bool enabled)
{
    (void)io;
    (void)enabled;
    return false;
}

int media_io_get_local_audio_level(MediaIo *io)
{
    if (!io)
        return 0;
    pthread_mutex_lock(&io->lock);
    int level = io->local_audio_level;
    pthread_mutex_unlock(&io->lock);
    return level;
}

int media_io_get_peer_audio_level(MediaIo *io, int user_id)
{
    if (!io || user_id <= 0)
        return 0;
    uint64_t now = media_monotonic_ms();
    int level = 0;
    pthread_mutex_lock(&io->lock);
    for (int i = 0; i < ANDROID_MAX_DECODERS; ++i) {
        AndroidDecoderSlot *s = &io->decoders[i];
        if (s->decoder && s->uid == user_id &&
            now - s->last_seen_ms <= ANDROID_DECODER_TIMEOUT_MS) {
            level = s->level;
            break;
        }
    }
    pthread_mutex_unlock(&io->lock);
    return level;
}

bool media_io_has_audio_device(MediaIo *io)
{
    return io && io->has_audio_device;
}

bool media_io_take_local_video_frame(MediaIo *io, uint64_t *in_out_seq,
                                     uint8_t *out_rgba, int max_bytes,
                                     int *out_w, int *out_h)
{
    (void)io;
    (void)in_out_seq;
    (void)out_rgba;
    (void)max_bytes;
    (void)out_w;
    (void)out_h;
    return false;
}

bool media_io_take_remote_video_frame(MediaIo *io, uint64_t *in_out_seq,
                                      int *out_user_id, uint8_t *out_rgba,
                                      int max_bytes, int *out_w, int *out_h)
{
    (void)io;
    (void)in_out_seq;
    (void)out_user_id;
    (void)out_rgba;
    (void)max_bytes;
    (void)out_w;
    (void)out_h;
    return false;
}
#elif defined(_WIN32)

#include "win_audio.h"

#include <opus.h>
#include <pthread.h>
#include <time.h>

#define WIN_AUDIO_RATE 48000
#define WIN_AUDIO_FRAME 960
#define WIN_PACKET_MAX 1024
#define WIN_MAX_DECODERS 16
#define WIN_DECODER_TIMEOUT_MS 700

typedef struct WinDecoderSlot {
    int user_id;
    OpusDecoder *decoder;
    int level;
    uint64_t last_seen_ms;
} WinDecoderSlot;

struct MediaIo {
    AromaWebRtc *rtc;
    pthread_mutex_t lock;
    bool running;
    bool muted;
    bool deafened;
    bool camera_enabled;
    bool has_audio_device;
    int local_audio_level;
    pthread_t capture_thread;
    pthread_t playback_thread;
    bool audio_threads_up;
    WinDecoderSlot decoders[WIN_MAX_DECODERS];
};

static uint64_t win_monotonic_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void win_sleep_ms(int ms)
{
    if (ms <= 0)
        return;
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static int win_pcm_level(const int16_t *pcm, size_t samples)
{
    if (!pcm || samples == 0)
        return 0;
    double sum = 0.0;
    for (size_t i = 0; i < samples; ++i) {
        double s = (double)pcm[i] / 32768.0;
        sum += s * s;
    }
    double rms = sqrt(sum / (double)samples);
    int level = (int)(rms * 350.0);
    if (level > 100)
        level = 100;
    if (level < 0)
        level = 0;
    return level;
}

static OpusDecoder *win_decoder_locked(MediaIo *io, int uid,
                                       WinDecoderSlot **out_slot)
{
    uint64_t now = win_monotonic_ms();
    int free_idx = -1;
    int oldest_idx = 0;
    for (int i = 0; i < WIN_MAX_DECODERS; ++i) {
        WinDecoderSlot *s = &io->decoders[i];
        if (s->user_id == uid && s->decoder) {
            s->last_seen_ms = now;
            if (out_slot)
                *out_slot = s;
            return s->decoder;
        }
        if (s->user_id == 0 && free_idx < 0)
            free_idx = i;
        if (s->last_seen_ms < io->decoders[oldest_idx].last_seen_ms)
            oldest_idx = i;
    }
    int idx = free_idx >= 0 ? free_idx : oldest_idx;
    WinDecoderSlot *s = &io->decoders[idx];
    if (s->decoder)
        opus_decoder_destroy(s->decoder);
    int err = 0;
    OpusDecoder *dec = opus_decoder_create(WIN_AUDIO_RATE, 1, &err);
    if (!dec || err != OPUS_OK) {
        if (dec)
            opus_decoder_destroy(dec);
        memset(s, 0, sizeof(*s));
        return NULL;
    }
    s->user_id = uid;
    s->decoder = dec;
    s->level = 0;
    s->last_seen_ms = now;
    if (out_slot)
        *out_slot = s;
    return dec;
}

static void *win_capture_main(void *arg)
{
    MediaIo *io = (MediaIo *)arg;
    WinCapture *cap = win_audio_capture_open(
        WIN_AUDIO_RATE, 1, audio_input_selected_index(), WIN_AUDIO_FRAME);
    if (!cap)
        fprintf(stderr, "mic: open failed\n");
    pthread_mutex_lock(&io->lock);
    io->has_audio_device = (cap != NULL);
    pthread_mutex_unlock(&io->lock);

    int err = 0;
    OpusEncoder *enc =
        opus_encoder_create(WIN_AUDIO_RATE, 1, OPUS_APPLICATION_VOIP, &err);
    if (enc && err == OPUS_OK) {
        opus_encoder_ctl(enc, OPUS_SET_BITRATE(24000));
        opus_encoder_ctl(enc, OPUS_SET_COMPLEXITY(5));
        opus_encoder_ctl(enc, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
    } else {
        if (enc)
            opus_encoder_destroy(enc);
        enc = NULL;
    }
    if (!enc)
        fprintf(stderr, "mic: no Opus encoder\n");

    int16_t pcm[WIN_AUDIO_FRAME];
    uint8_t packet[WIN_PACKET_MAX];
    NoiseSuppressor *ns = ns_create(WIN_AUDIO_RATE);
    Aec *aec = aec_create(WIN_AUDIO_RATE);

    for (;;) {
        pthread_mutex_lock(&io->lock);
        bool run = io->running;
        bool muted = io->muted;
        pthread_mutex_unlock(&io->lock);
        if (!run)
            break;

        if (!cap) {
            memset(pcm, 0, sizeof(pcm));
            win_sleep_ms(20);
        } else {
            size_t got = win_audio_capture_read(cap, pcm, WIN_AUDIO_FRAME, 100);
            pthread_mutex_lock(&io->lock);
            run = io->running;
            bool now_muted = io->muted;
            pthread_mutex_unlock(&io->lock);
            if (!run)
                break;
            if (got < WIN_AUDIO_FRAME)
                continue;
            muted = now_muted;
            aec_process(aec, pcm, WIN_AUDIO_FRAME);
            ns_process(ns, pcm, WIN_AUDIO_FRAME);
        }

        int level = muted ? 0 : win_pcm_level(pcm, WIN_AUDIO_FRAME);
        pthread_mutex_lock(&io->lock);
        io->local_audio_level = level;
        bool m = io->muted;
        pthread_mutex_unlock(&io->lock);

        if (!m && enc && cap) {
            int32_t n = opus_encode(enc, pcm, WIN_AUDIO_FRAME, packet,
                                    (int32_t)sizeof(packet));
            if (n > 0)
                (void)aroma_webrtc_push_audio_opus(io->rtc, packet, (size_t)n,
                                                   20);
        }
    }

    if (enc)
        opus_encoder_destroy(enc);
    if (cap)
        win_audio_capture_close(cap);
    aec_destroy(aec);
    ns_destroy(ns);
    pthread_mutex_lock(&io->lock);
    io->local_audio_level = 0;
    io->has_audio_device = false;
    pthread_mutex_unlock(&io->lock);
    return NULL;
}

static void *win_playback_main(void *arg)
{
    MediaIo *io = (MediaIo *)arg;
    WinPlayback *play = win_audio_play_open(
        WIN_AUDIO_RATE, 1, audio_output_selected_index());
    if (!play)
        fprintf(stderr, "speaker: open failed\n");

    uint8_t packet[WIN_PACKET_MAX];
    int16_t pcm[WIN_AUDIO_FRAME];
    int16_t out_pcm[WIN_AUDIO_FRAME];
    int32_t mix[WIN_AUDIO_FRAME];

    for (;;) {
        pthread_mutex_lock(&io->lock);
        bool run = io->running;
        bool deaf = io->deafened;
        pthread_mutex_unlock(&io->lock);
        if (!run)
            break;

        memset(mix, 0, sizeof(mix));
        int packets = 0;
        int max_frames = 0;
        for (int burst = 0; burst < 8; ++burst) {
            int uid = 0;
            int n = aroma_webrtc_pop_audio_opus(io->rtc, &uid, packet,
                                                (int)sizeof(packet));
            if (n <= 0)
                break;
            pthread_mutex_lock(&io->lock);
            WinDecoderSlot *slot = NULL;
            OpusDecoder *dec = win_decoder_locked(io, uid, &slot);
            if (dec) {
                int samples = opus_decode(dec, packet, n, pcm, WIN_AUDIO_FRAME,
                                          0);
                if (samples > 0) {
                    if (samples > WIN_AUDIO_FRAME)
                        samples = WIN_AUDIO_FRAME;
                    int lvl = win_pcm_level(pcm, (size_t)samples);
                    if (slot) {
                        slot->level = lvl;
                        slot->last_seen_ms = win_monotonic_ms();
                    }
                    for (int s = 0; s < samples; ++s)
                        mix[s] += pcm[s];
                    if (samples > max_frames)
                        max_frames = samples;
                    ++packets;
                }
            }
            pthread_mutex_unlock(&io->lock);
        }

        pthread_mutex_lock(&io->lock);
        deaf = io->deafened;
        pthread_mutex_unlock(&io->lock);

        if (play && packets > 0 && max_frames > 0 && !deaf) {
            for (int s = 0; s < max_frames; ++s) {
                int32_t v = mix[s];
                if (v > 32767)
                    v = 32767;
                else if (v < -32768)
                    v = -32768;
                out_pcm[s] = (int16_t)v;
            }
            aec_far_end(out_pcm, (size_t)max_frames);
            if (!win_audio_play_write(play, out_pcm, (size_t)max_frames))
                win_sleep_ms(12);
        } else {
            win_sleep_ms(12);
        }
    }

    if (play)
        win_audio_play_close(play);
    pthread_mutex_lock(&io->lock);
    for (int i = 0; i < WIN_MAX_DECODERS; ++i) {
        if (io->decoders[i].decoder)
            opus_decoder_destroy(io->decoders[i].decoder);
        memset(&io->decoders[i], 0, sizeof(io->decoders[i]));
    }
    pthread_mutex_unlock(&io->lock);
    return NULL;
}

MediaIo *media_io_create(AromaWebRtc *rtc)
{
    MediaIo *io = (MediaIo *)calloc(1, sizeof(*io));
    if (!io)
        return NULL;
    io->rtc = rtc;
    pthread_mutex_init(&io->lock, NULL);
    return io;
}

void media_io_destroy(MediaIo *io)
{
    if (!io)
        return;
    media_io_stop(io);
    pthread_mutex_destroy(&io->lock);
    free(io);
}

void media_io_start(MediaIo *io)
{
    if (!io)
        return;
    pthread_mutex_lock(&io->lock);
    if (io->running) {
        pthread_mutex_unlock(&io->lock);
        return;
    }
    io->running = true;
    io->muted = false;
    io->deafened = false;
    io->camera_enabled = false;
    pthread_mutex_unlock(&io->lock);

    if (pthread_create(&io->capture_thread, NULL, win_capture_main, io) == 0) {
        if (pthread_create(&io->playback_thread, NULL, win_playback_main,
                           io) == 0) {
            io->audio_threads_up = true;
        } else {
            pthread_mutex_lock(&io->lock);
            io->running = false;
            pthread_mutex_unlock(&io->lock);
            pthread_join(io->capture_thread, NULL);
            return;
        }
    }
}

void media_io_stop(MediaIo *io)
{
    if (!io)
        return;
    pthread_mutex_lock(&io->lock);
    bool was_running = io->running;
    io->running = false;
    io->camera_enabled = false;
    pthread_mutex_unlock(&io->lock);
    if (!was_running)
        return;
    if (io->audio_threads_up) {
        pthread_join(io->capture_thread, NULL);
        pthread_join(io->playback_thread, NULL);
        io->audio_threads_up = false;
    }
    pthread_mutex_lock(&io->lock);
    io->local_audio_level = 0;
    io->has_audio_device = false;
    pthread_mutex_unlock(&io->lock);
}

void media_io_set_muted(MediaIo *io, bool muted)
{
    if (!io)
        return;
    pthread_mutex_lock(&io->lock);
    io->muted = muted;
    if (muted)
        io->local_audio_level = 0;
    pthread_mutex_unlock(&io->lock);
}

void media_io_set_deafened(MediaIo *io, bool deafened)
{
    if (!io)
        return;
    pthread_mutex_lock(&io->lock);
    io->deafened = deafened;
    pthread_mutex_unlock(&io->lock);
}

bool media_io_set_camera_enabled(MediaIo *io, bool enabled)
{
    (void)io;
    (void)enabled;
    return false;
}

int media_io_get_local_audio_level(MediaIo *io)
{
    if (!io)
        return 0;
    pthread_mutex_lock(&io->lock);
    int lvl = io->local_audio_level;
    pthread_mutex_unlock(&io->lock);
    return lvl;
}

int media_io_get_peer_audio_level(MediaIo *io, int user_id)
{
    if (!io || user_id <= 0)
        return 0;
    uint64_t now = win_monotonic_ms();
    int lvl = 0;
    pthread_mutex_lock(&io->lock);
    for (int i = 0; i < WIN_MAX_DECODERS; ++i) {
        WinDecoderSlot *s = &io->decoders[i];
        if (s->user_id == user_id && s->decoder &&
            now >= s->last_seen_ms &&
            now - s->last_seen_ms < WIN_DECODER_TIMEOUT_MS) {
            lvl = s->level;
            break;
        }
    }
    pthread_mutex_unlock(&io->lock);
    return lvl;
}

bool media_io_has_audio_device(MediaIo *io)
{
    if (!io)
        return false;
    pthread_mutex_lock(&io->lock);
    bool has = io->has_audio_device;
    pthread_mutex_unlock(&io->lock);
    return has;
}

bool media_io_take_local_video_frame(MediaIo *io, uint64_t *in_out_seq,
                                     uint8_t *out_rgba, int max_bytes,
                                     int *out_w, int *out_h)
{
    (void)io;
    (void)in_out_seq;
    (void)out_rgba;
    (void)max_bytes;
    (void)out_w;
    (void)out_h;
    return false;
}

bool media_io_take_remote_video_frame(MediaIo *io, uint64_t *in_out_seq,
                                      int *out_user_id, uint8_t *out_rgba,
                                      int max_bytes, int *out_w, int *out_h)
{
    (void)io;
    (void)in_out_seq;
    (void)out_user_id;
    (void)out_rgba;
    (void)max_bytes;
    (void)out_w;
    (void)out_h;
    return false;
}
#else

#ifndef __EMSCRIPTEN__

#include <pthread.h>
#define MAX_VIDEO_PEERS 8
typedef struct PeerVideo {
    int user_id, w, h;
    uint64_t seq;
    uint8_t *rgba;
} PeerVideo;


static bool take_peer_frame(PeerVideo *v, pthread_mutex_t *lock, uint64_t *seq,
                            int *uid, uint8_t *out, int max, int *w, int *h)
{
    PeerVideo *best = NULL;
    pthread_mutex_lock(lock);
    for (int i = 0; i < MAX_VIDEO_PEERS; ++i)
        if (v[i].rgba && v[i].seq > *seq && (!best || v[i].seq < best->seq))
            best = &v[i];
    bool ok = best && best->w * best->h * 4 <= max;
    if (ok) {
        memcpy(out, best->rgba, (size_t)best->w * best->h * 4);
        *seq = best->seq;
        *uid = best->user_id;
        *w = best->w;
        *h = best->h;
    }
    pthread_mutex_unlock(lock);
    return ok;
}
#endif

#if !defined(__EMSCRIPTEN__)

#include <dlfcn.h>
#include <pthread.h>
#include <pulse/error.h>
#include <pulse/simple.h>
#include <time.h>
#include <unistd.h>

#define AUDIO_SAMPLE_RATE 48000
#define AUDIO_CHANNELS 1
#define AUDIO_FRAME_SAMPLES 960
#define MAX_DECODER_SLOTS 16
#define MAX_VIDEO_BYTES (640 * 480 * 4)

typedef struct OpusEncoder OpusEncoder;
typedef struct OpusDecoder OpusDecoder;

typedef OpusEncoder *(*fn_opus_encoder_create)(int32_t fs, int channels,
                                               int application, int *error);
typedef int32_t (*fn_opus_encode)(OpusEncoder *st, const int16_t *pcm,
                                  int frame_size, unsigned char *data,
                                  int32_t max_data_bytes);
typedef void (*fn_opus_encoder_destroy)(OpusEncoder *st);
typedef OpusDecoder *(*fn_opus_decoder_create)(int32_t fs, int channels,
                                               int *error);
typedef int (*fn_opus_decode)(OpusDecoder *st, const unsigned char *data,
                              int32_t len, int16_t *pcm, int frame_size,
                              int decode_fec);
typedef void (*fn_opus_decoder_destroy)(OpusDecoder *st);

typedef struct GstMapInfo {
    void *memory;
    uint32_t flags;
    uint8_t *data;
    size_t size;
    size_t maxsize;
    void *user_data[4];
    void *_gst_reserved[4];
} GstMapInfo;

typedef struct GstError {
    uint32_t domain;
    int code;
    char *message;
} GstError;

typedef void (*fn_gst_init)(int *argc, char ***argv);
typedef void *(*fn_gst_parse_launch)(const char *desc, GstError **error);
typedef int (*fn_gst_element_set_state)(void *el, int state);
typedef int (*fn_gst_element_get_state)(void *el, int *state, int *pending,
                                        uint64_t timeout);
typedef void (*fn_gst_object_unref)(void *obj);
typedef void *(*fn_gst_bin_get_by_name)(void *bin, const char *name);
typedef void *(*fn_gst_buffer_new_allocate)(void *alloc, size_t size,
                                            void *params);
typedef size_t (*fn_gst_buffer_fill)(void *buf, size_t offset, const void *src,
                                     size_t size);
typedef int (*fn_gst_buffer_map)(void *buf, GstMapInfo *info, int flags);
typedef void (*fn_gst_buffer_unmap)(void *buf, GstMapInfo *info);
typedef void *(*fn_gst_sample_get_buffer)(void *sample);
typedef void *(*fn_gst_sample_get_caps)(void *sample);
typedef void *(*fn_gst_caps_get_structure)(void *caps, unsigned int idx);
typedef int (*fn_gst_structure_get_int)(void *st, const char *field, int *val);
typedef void (*fn_gst_mini_object_unref)(void *obj);
typedef void (*fn_g_error_free)(GstError *err);
typedef void *(*fn_gst_app_sink_try_pull_sample)(void *sink, uint64_t timeout);
typedef int (*fn_gst_app_src_push_buffer)(void *src, void *buf);

typedef struct PeerAudioSlot {
    int user_id;
    OpusDecoder *decoder;
    int level;
    uint64_t last_seen_ms;
} PeerAudioSlot;

struct MediaIo {
    AromaWebRtc *rtc;
    pthread_mutex_t lock;

    bool running;
    bool muted;
    bool deafened;
    bool camera_enabled;
    bool has_audio_device;
    int local_audio_level;


    void *opus_lib;
    fn_opus_encoder_create opus_encoder_create;
    fn_opus_encode opus_encode;
    fn_opus_encoder_destroy opus_encoder_destroy;
    fn_opus_decoder_create opus_decoder_create;
    fn_opus_decode opus_decode;
    fn_opus_decoder_destroy opus_decoder_destroy;


    bool gst_ready;
    void *gst_lib;
    void *gst_app_lib;
    void *glib_lib;
    fn_gst_init gst_init;
    fn_gst_parse_launch gst_parse_launch;
    fn_gst_element_set_state gst_element_set_state;
    fn_gst_element_get_state gst_element_get_state;
    fn_gst_object_unref gst_object_unref;
    fn_gst_bin_get_by_name gst_bin_get_by_name;
    fn_gst_buffer_new_allocate gst_buffer_new_allocate;
    fn_gst_buffer_fill gst_buffer_fill;
    fn_gst_buffer_map gst_buffer_map;
    fn_gst_buffer_unmap gst_buffer_unmap;
    fn_gst_sample_get_buffer gst_sample_get_buffer;
    fn_gst_sample_get_caps gst_sample_get_caps;
    fn_gst_caps_get_structure gst_caps_get_structure;
    fn_gst_structure_get_int gst_structure_get_int;
    fn_gst_mini_object_unref gst_mini_object_unref;
    fn_g_error_free g_error_free;
    fn_gst_app_sink_try_pull_sample gst_app_sink_try_pull_sample;
    fn_gst_app_src_push_buffer gst_app_src_push_buffer;

    PeerAudioSlot decoders[MAX_DECODER_SLOTS];
    PeerVideo video[MAX_VIDEO_PEERS];
    uint64_t video_seq;


    uint8_t *local_rgba;
    int local_w;
    int local_h;
    int local_bytes;
    uint64_t local_seq;

    uint8_t *remote_rgba;
    int remote_user_id;
    int remote_w;
    int remote_h;
    int remote_bytes;
    uint64_t remote_seq;

    bool audio_threads_up;
    pthread_t capture_thread;
    pthread_t playback_thread;

    bool video_threads_up;
    pthread_t video_rx_thread;

    bool camera_thread_up;
    pthread_t camera_thread;
};

static uint64_t monotonic_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void sleep_ms(int ms)
{
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

static int compute_pcm_level(const int16_t *pcm, size_t samples)
{
    if (!pcm || samples == 0)
        return 0;
    double sum = 0.0;
    for (size_t i = 0; i < samples; ++i) {
        double s = (double)pcm[i] / 32768.0;
        sum += s * s;
    }
    double rms = sqrt(sum / (double)samples);
    int level = (int)(rms * 350.0);
    if (level > 100)
        level = 100;
    return level;
}

static void load_opus(MediaIo *io)
{
    io->opus_lib = dlopen("libopus.so.0", RTLD_LAZY);
    if (!io->opus_lib)
        io->opus_lib = dlopen("libopus.so", RTLD_LAZY);
    if (!io->opus_lib)
        return;
    io->opus_encoder_create =
        (fn_opus_encoder_create)dlsym(io->opus_lib, "opus_encoder_create");
    io->opus_encode = (fn_opus_encode)dlsym(io->opus_lib, "opus_encode");
    io->opus_encoder_destroy =
        (fn_opus_encoder_destroy)dlsym(io->opus_lib, "opus_encoder_destroy");
    io->opus_decoder_create =
        (fn_opus_decoder_create)dlsym(io->opus_lib, "opus_decoder_create");
    io->opus_decode = (fn_opus_decode)dlsym(io->opus_lib, "opus_decode");
    io->opus_decoder_destroy =
        (fn_opus_decoder_destroy)dlsym(io->opus_lib, "opus_decoder_destroy");
    if (!io->opus_encoder_create || !io->opus_encode ||
        !io->opus_encoder_destroy || !io->opus_decoder_create ||
        !io->opus_decode || !io->opus_decoder_destroy) {
        dlclose(io->opus_lib);
        io->opus_lib = NULL;
    }
}

static void load_gst(MediaIo *io)
{
    io->gst_lib = dlopen("libgstreamer-1.0.so.0", RTLD_LAZY);
    io->gst_app_lib = dlopen("libgstapp-1.0.so.0", RTLD_LAZY);
    io->glib_lib = dlopen("libglib-2.0.so.0", RTLD_LAZY);
    if (!io->gst_lib || !io->gst_app_lib)
        return;

    io->gst_init = (fn_gst_init)dlsym(io->gst_lib, "gst_init");
    io->gst_parse_launch =
        (fn_gst_parse_launch)dlsym(io->gst_lib, "gst_parse_launch");
    io->gst_element_set_state =
        (fn_gst_element_set_state)dlsym(io->gst_lib, "gst_element_set_state");
    io->gst_element_get_state =
        (fn_gst_element_get_state)dlsym(io->gst_lib, "gst_element_get_state");
    io->gst_object_unref =
        (fn_gst_object_unref)dlsym(io->gst_lib, "gst_object_unref");
    io->gst_bin_get_by_name =
        (fn_gst_bin_get_by_name)dlsym(io->gst_lib, "gst_bin_get_by_name");
    io->gst_buffer_new_allocate = (fn_gst_buffer_new_allocate)dlsym(
        io->gst_lib, "gst_buffer_new_allocate");
    io->gst_buffer_fill =
        (fn_gst_buffer_fill)dlsym(io->gst_lib, "gst_buffer_fill");
    io->gst_buffer_map =
        (fn_gst_buffer_map)dlsym(io->gst_lib, "gst_buffer_map");
    io->gst_buffer_unmap =
        (fn_gst_buffer_unmap)dlsym(io->gst_lib, "gst_buffer_unmap");
    io->gst_sample_get_buffer =
        (fn_gst_sample_get_buffer)dlsym(io->gst_lib, "gst_sample_get_buffer");
    io->gst_sample_get_caps =
        (fn_gst_sample_get_caps)dlsym(io->gst_lib, "gst_sample_get_caps");
    io->gst_caps_get_structure = (fn_gst_caps_get_structure)dlsym(
        io->gst_lib, "gst_caps_get_structure");
    io->gst_structure_get_int =
        (fn_gst_structure_get_int)dlsym(io->gst_lib, "gst_structure_get_int");
    io->gst_mini_object_unref =
        (fn_gst_mini_object_unref)dlsym(io->gst_lib, "gst_mini_object_unref");
    io->gst_app_sink_try_pull_sample = (fn_gst_app_sink_try_pull_sample)dlsym(
        io->gst_app_lib, "gst_app_sink_try_pull_sample");
    io->gst_app_src_push_buffer = (fn_gst_app_src_push_buffer)dlsym(
        io->gst_app_lib, "gst_app_src_push_buffer");
    if (io->glib_lib)
        io->g_error_free = (fn_g_error_free)dlsym(io->glib_lib, "g_error_free");

    if (io->gst_init && io->gst_parse_launch && io->gst_element_set_state &&
        io->gst_element_get_state && io->gst_object_unref &&
        io->gst_bin_get_by_name && io->gst_buffer_new_allocate &&
        io->gst_buffer_fill && io->gst_buffer_map && io->gst_buffer_unmap &&
        io->gst_sample_get_buffer && io->gst_sample_get_caps &&
        io->gst_caps_get_structure && io->gst_structure_get_int &&
        io->gst_mini_object_unref && io->gst_app_sink_try_pull_sample &&
        io->gst_app_src_push_buffer) {
        io->gst_init(NULL, NULL);
        io->gst_ready = true;
    }
}

static void *audio_capture_main(void *arg)
{
    MediaIo *io = (MediaIo *)arg;
    pa_sample_spec ss = {
        .format = PA_SAMPLE_S16LE,
        .rate = AUDIO_SAMPLE_RATE,
        .channels = AUDIO_CHANNELS,
    };
    pa_buffer_attr attr = {
        .maxlength = (uint32_t)-1,
        .tlength = (uint32_t)-1,
        .prebuf = (uint32_t)-1,
        .minreq = (uint32_t)-1,
        .fragsize = AUDIO_FRAME_SAMPLES * sizeof(int16_t) * 2,
    };
    int pa_err = 0;
    const char *rec_dev = audio_input_selected_name();
    pa_simple *pa_rec = pa_simple_new(
        NULL, "Ember", PA_STREAM_RECORD, rec_dev, "Voice Microphone",
        &ss, NULL, &attr, &pa_err);
    if (!pa_rec)
        fprintf(stderr, "mic: open failed: %s\n", pa_strerror(pa_err));
    pthread_mutex_lock(&io->lock);
    io->has_audio_device = (pa_rec != NULL);
    pthread_mutex_unlock(&io->lock);

    OpusEncoder *enc = NULL;
    if (io->opus_lib) {
        int opus_err = 0;
        enc = io->opus_encoder_create(AUDIO_SAMPLE_RATE, AUDIO_CHANNELS, 2048,
                                      &opus_err);
    }

    int16_t pcm[AUDIO_FRAME_SAMPLES];
    uint8_t opus_pkt[1024];
    NoiseSuppressor *ns = ns_create(AUDIO_SAMPLE_RATE);
    Aec *aec = aec_create(AUDIO_SAMPLE_RATE);
    unsigned frames = 0, sent = 0, rejected = 0;
    int peak = 0;
    if (!enc)
        fprintf(stderr, "mic: no Opus encoder\n");
    for (;;) {
        pthread_mutex_lock(&io->lock);
        bool run = io->running;
        bool muted = io->muted;
        pthread_mutex_unlock(&io->lock);
        if (!run)
            break;

        if (pa_rec) {
            int err = 0;
            if (pa_simple_read(pa_rec, pcm, sizeof(pcm), &err) < 0) {
                fprintf(stderr, "mic: read failed: %s\n", pa_strerror(err));
                pa_simple_free(pa_rec);
                pa_rec = pa_simple_new(NULL, "Ember", PA_STREAM_RECORD,
                                       rec_dev, "Voice Microphone", &ss, NULL,
                                       &attr, &pa_err);
                sleep_ms(20);
                continue;
            }
            aec_process(aec, pcm, AUDIO_FRAME_SAMPLES);
            ns_process(ns, pcm, AUDIO_FRAME_SAMPLES);
        } else {
            memset(pcm, 0, sizeof(pcm));
            sleep_ms(20);
        }

        int level = muted ? 0 : compute_pcm_level(pcm, AUDIO_FRAME_SAMPLES);
        pthread_mutex_lock(&io->lock);
        io->local_audio_level = level;
        pthread_mutex_unlock(&io->lock);

        if (!muted && enc && pa_rec) {
            int32_t n = io->opus_encode(enc, pcm, AUDIO_FRAME_SAMPLES, opus_pkt,
                                        60 );
            if (n > 0) {
                if (aroma_webrtc_push_audio_opus(io->rtc, opus_pkt, (size_t)n,
                                                 20))
                    ++sent;
                else
                    ++rejected;
            }
        }
        for (int i = 0; i < AUDIO_FRAME_SAMPLES; ++i)
            if (abs(pcm[i]) > peak)
                peak = abs(pcm[i]);
        if (++frames == 250) {
            fprintf(stderr, "mic: peak=%d sent=%u rejected=%u muted=%d\n",
                    peak, sent, rejected, muted);
            frames = sent = rejected = 0;
            peak = 0;
        }
    }

    if (enc && io->opus_encoder_destroy)
        io->opus_encoder_destroy(enc);
    if (pa_rec)
        pa_simple_free(pa_rec);
    aec_destroy(aec);
    ns_destroy(ns);
    pthread_mutex_lock(&io->lock);
    io->local_audio_level = 0;
    pthread_mutex_unlock(&io->lock);
    return NULL;
}

static OpusDecoder *decoder_for_peer(MediaIo *io, int user_id,
                                     PeerAudioSlot **out_slot)
{
    uint64_t now = monotonic_ms();
    int free_idx = -1;
    int oldest_idx = 0;
    for (int i = 0; i < MAX_DECODER_SLOTS; ++i) {
        if (io->decoders[i].user_id == user_id && io->decoders[i].decoder) {
            io->decoders[i].last_seen_ms = now;
            if (out_slot)
                *out_slot = &io->decoders[i];
            return io->decoders[i].decoder;
        }
        if (io->decoders[i].user_id == 0 && free_idx < 0)
            free_idx = i;
        if (io->decoders[i].last_seen_ms < io->decoders[oldest_idx].last_seen_ms)
            oldest_idx = i;
    }
    if (!io->opus_lib)
        return NULL;
    int idx = free_idx >= 0 ? free_idx : oldest_idx;
    if (io->decoders[idx].decoder && io->opus_decoder_destroy)
        io->opus_decoder_destroy(io->decoders[idx].decoder);
    int err = 0;
    OpusDecoder *dec =
        io->opus_decoder_create(AUDIO_SAMPLE_RATE, AUDIO_CHANNELS, &err);
    io->decoders[idx].user_id = dec ? user_id : 0;
    io->decoders[idx].decoder = dec;
    io->decoders[idx].level = 0;
    io->decoders[idx].last_seen_ms = now;
    if (out_slot)
        *out_slot = &io->decoders[idx];
    return dec;
}

static void *audio_playback_main(void *arg)
{
    MediaIo *io = (MediaIo *)arg;
    pa_sample_spec ss = {
        .format = PA_SAMPLE_S16LE,
        .rate = AUDIO_SAMPLE_RATE,
        .channels = AUDIO_CHANNELS,
    };
    pa_buffer_attr attr = {
        .maxlength = (uint32_t)-1,
        .tlength = AUDIO_FRAME_SAMPLES * sizeof(int16_t) * 3,
        .prebuf = AUDIO_FRAME_SAMPLES * sizeof(int16_t),
        .minreq = (uint32_t)-1,
        .fragsize = (uint32_t)-1,
    };
    int pa_err = 0;
    const char *play_dev = audio_output_selected_name();
    pa_simple *pa_play = pa_simple_new(
        NULL, "Ember", PA_STREAM_PLAYBACK, play_dev, "Voice Playback",
        &ss, NULL, &attr, &pa_err);
    if (!pa_play)
        fprintf(stderr, "speaker: open failed: %s\n", pa_strerror(pa_err));

    uint8_t opus_pkt[2048];
    int16_t pcm[AUDIO_FRAME_SAMPLES];
    int32_t mix[AUDIO_FRAME_SAMPLES];
    int16_t out_pcm[AUDIO_FRAME_SAMPLES];

    for (;;) {
        pthread_mutex_lock(&io->lock);
        bool run = io->running;
        bool deaf = io->deafened;
        pthread_mutex_unlock(&io->lock);
        if (!run)
            break;

        memset(mix, 0, sizeof(mix));
        int packets_pulled = 0;
        for (int burst = 0; burst < 8; ++burst) {
            int uid = 0;
            int n = aroma_webrtc_pop_audio_opus(io->rtc, &uid, opus_pkt,
                                                sizeof(opus_pkt));
            if (n <= 0)
                break;
            pthread_mutex_lock(&io->lock);
            PeerAudioSlot *slot = NULL;
            OpusDecoder *dec = decoder_for_peer(io, uid, &slot);
            if (dec) {
                int samples = io->opus_decode(dec, opus_pkt, n, pcm,
                                              AUDIO_FRAME_SAMPLES, 0);
                if (samples > 0) {
                    int lvl = compute_pcm_level(pcm, (size_t)samples);
                    if (slot)
                        slot->level = lvl;
                    for (int s = 0; s < samples && s < AUDIO_FRAME_SAMPLES; ++s)
                        mix[s] += pcm[s];
                    ++packets_pulled;
                }
            }
            pthread_mutex_unlock(&io->lock);
        }

        if (packets_pulled > 0 && pa_play && !deaf) {
            for (int s = 0; s < AUDIO_FRAME_SAMPLES; ++s) {
                int32_t v = mix[s];
                if (v > 32767)
                    v = 32767;
                else if (v < -32768)
                    v = -32768;
                out_pcm[s] = (int16_t)v;
            }
            int err = 0;
            aec_far_end(out_pcm, AUDIO_FRAME_SAMPLES);
            pa_simple_write(pa_play, out_pcm, sizeof(out_pcm), &err);
        } else {
            sleep_ms(12);
        }
    }

    if (pa_play)
        pa_simple_free(pa_play);
    pthread_mutex_lock(&io->lock);
    for (int i = 0; i < MAX_DECODER_SLOTS; ++i) {
        if (io->decoders[i].decoder && io->opus_decoder_destroy)
            io->opus_decoder_destroy(io->decoders[i].decoder);
        memset(&io->decoders[i], 0, sizeof(io->decoders[i]));
    }
    pthread_mutex_unlock(&io->lock);
    return NULL;
}

static bool extract_sample_wh(MediaIo *io, void *sample, int *w, int *h)
{
    void *caps = io->gst_sample_get_caps(sample);
    if (!caps)
        return false;
    void *st = io->gst_caps_get_structure(caps, 0);
    if (!st)
        return false;
    return io->gst_structure_get_int(st, "width", w) &&
           io->gst_structure_get_int(st, "height", h);
}

static void *launch_camera_pipeline(MediaIo *io, const char *desc)
{
    GstError *err = NULL;
    void *p = io->gst_parse_launch(desc, &err);
    if (err) {
        if (io->g_error_free)
            io->g_error_free(err);
        if (p) {
            io->gst_element_set_state(p, 1);
            io->gst_object_unref(p);
        }
        return NULL;
    }
    if (!p)
        return NULL;

    if (io->gst_element_set_state(p, 4) == 0) {
        io->gst_element_set_state(p, 1);
        io->gst_object_unref(p);
        return NULL;
    }
    int cur = 0, pend = 0;
    int rc = io->gst_element_get_state(p, &cur, &pend, 1500000000ULL);
    if (rc == 0) {
        io->gst_element_set_state(p, 1);
        io->gst_object_unref(p);
        return NULL;
    }
    return p;
}

static void *camera_main(void *arg)
{
    MediaIo *io = (MediaIo *)arg;
    if (!io->gst_ready)
        return NULL;

    static const char *const pipelines[] = {
        "v4l2src device=/dev/video0 ! decodebin ! videoconvert ! videoscale ! videorate ! video/x-raw,width=320,height=240,framerate=15/1 ! tee name=t "
        "t. ! queue max-size-buffers=2 leaky=downstream ! videoconvert ! video/x-raw,format=RGBA ! appsink name=preview drop=true max-buffers=2 "
        "t. ! queue max-size-buffers=2 leaky=downstream ! videoconvert ! video/x-raw,format=I420 ! vp8enc deadline=1 target-bitrate=350000 error-resilient=1 keyframe-max-dist=30 ! appsink name=vp8out drop=true max-buffers=2",
        "v4l2src device=/dev/video1 ! decodebin ! videoconvert ! videoscale ! videorate ! video/x-raw,width=320,height=240,framerate=15/1 ! tee name=t "
        "t. ! queue max-size-buffers=2 leaky=downstream ! videoconvert ! video/x-raw,format=RGBA ! appsink name=preview drop=true max-buffers=2 "
        "t. ! queue max-size-buffers=2 leaky=downstream ! videoconvert ! video/x-raw,format=I420 ! vp8enc deadline=1 target-bitrate=350000 error-resilient=1 keyframe-max-dist=30 ! appsink name=vp8out drop=true max-buffers=2",
    };

    void *pipeline = NULL;
    for (int i = 0; i < 2 && !pipeline; ++i)
        pipeline = launch_camera_pipeline(io, pipelines[i]);
    if (!pipeline) {
        fprintf(stderr, "camera: no usable device (check GStreamer "
                        "good plugins and /dev/video*)\n");
        return NULL;
    }

    void *preview_sink = io->gst_bin_get_by_name(pipeline, "preview");
    void *vp8_sink = io->gst_bin_get_by_name(pipeline, "vp8out");

    for (;;) {
        pthread_mutex_lock(&io->lock);
        bool active = io->running && io->camera_enabled;
        pthread_mutex_unlock(&io->lock);
        if (!active)
            break;

        bool did_work = false;
        if (preview_sink) {
            void *sample =
                io->gst_app_sink_try_pull_sample(preview_sink, 5000000ULL);
            if (sample) {
                did_work = true;
                int w = 0, h = 0;
                void *buf = io->gst_sample_get_buffer(sample);
                if (buf && extract_sample_wh(io, sample, &w, &h)) {
                    GstMapInfo map = {0};
                    if (io->gst_buffer_map(buf, &map, 1) && map.data &&
                        map.size > 0 && map.size <= MAX_VIDEO_BYTES) {
                        pthread_mutex_lock(&io->lock);
                        if (!io->local_rgba)
                            io->local_rgba = malloc(MAX_VIDEO_BYTES);
                        if (io->local_rgba) {
                            memcpy(io->local_rgba, map.data, map.size);
                            io->local_w = w;
                            io->local_h = h;
                            io->local_bytes = (int)map.size;
                            ++io->local_seq;
                        }
                        pthread_mutex_unlock(&io->lock);
                        io->gst_buffer_unmap(buf, &map);
                    }
                }
                io->gst_mini_object_unref(sample);
            }
        }
        if (vp8_sink) {
            void *sample =
                io->gst_app_sink_try_pull_sample(vp8_sink, 5000000ULL);
            if (sample) {
                did_work = true;
                void *buf = io->gst_sample_get_buffer(sample);
                if (buf) {
                    GstMapInfo map = {0};
                    if (io->gst_buffer_map(buf, &map, 1) && map.data &&
                        map.size > 0) {
                        aroma_webrtc_push_video_vp8(io->rtc, map.data, map.size,
                                                    66);
                        io->gst_buffer_unmap(buf, &map);
                    }
                }
                io->gst_mini_object_unref(sample);
            }
        }
        if (!did_work)
            sleep_ms(10);
    }

    if (preview_sink)
        io->gst_object_unref(preview_sink);
    if (vp8_sink)
        io->gst_object_unref(vp8_sink);
    io->gst_element_set_state(pipeline, 1);
    io->gst_object_unref(pipeline);
    return NULL;
}

static void *video_rx_main(void *arg)
{
    MediaIo *io = (MediaIo *)arg;
    struct { int uid; void *pipe, *src, *sink; } d[MAX_VIDEO_PEERS] = {0};
    uint8_t *vp8 = malloc(512 * 1024);
    while (vp8) {
        pthread_mutex_lock(&io->lock);
        bool run = io->running;
        pthread_mutex_unlock(&io->lock);
        if (!run)
            break;
        int uid = 0;
        int len = aroma_webrtc_pop_video_vp8(io->rtc, &uid, vp8, 512 * 1024);
        if (len > 0) {
            int i = 0;
            while (i < MAX_VIDEO_PEERS && d[i].pipe && d[i].uid != uid)
                ++i;
            if (i < MAX_VIDEO_PEERS && !d[i].pipe) {
                d[i].pipe = launch_camera_pipeline(io,
                    "appsrc name=src do-timestamp=true format=time is-live=true "
                    "caps=\"video/x-vp8\" ! queue ! vp8dec ! videoconvert ! "
                    "video/x-raw,format=RGBA ! appsink name=out drop=true max-buffers=2");
                if (d[i].pipe) {
                    d[i].uid = uid;
                    d[i].src = io->gst_bin_get_by_name(d[i].pipe, "src");
                    d[i].sink = io->gst_bin_get_by_name(d[i].pipe, "out");
                }
            }
            if (i < MAX_VIDEO_PEERS && d[i].src) {
                void *buf = io->gst_buffer_new_allocate(NULL, (size_t)len, NULL);
                if (buf) {
                    io->gst_buffer_fill(buf, 0, vp8, (size_t)len);
                    io->gst_app_src_push_buffer(d[i].src, buf);
                }
            }
        }
        for (int i = 0; i < MAX_VIDEO_PEERS; ++i) {
            void *sample = d[i].sink
                ? io->gst_app_sink_try_pull_sample(d[i].sink, 0) : NULL;
            if (!sample)
                continue;
            int w = 0, h = 0;
            void *buf = io->gst_sample_get_buffer(sample);
            GstMapInfo map = {0};
            if (buf && extract_sample_wh(io, sample, &w, &h) &&
                io->gst_buffer_map(buf, &map, 1)) {
                pthread_mutex_lock(&io->lock);
                PeerVideo *v = &io->video[i];
                if (!v->rgba)
                    v->rgba = malloc(MAX_VIDEO_BYTES);
                if (v->rgba && map.size <= MAX_VIDEO_BYTES &&
                    map.size >= (size_t)w * h * 4) {
                    memcpy(v->rgba, map.data, map.size);
                    v->user_id = d[i].uid;
                    v->w = w;
                    v->h = h;
                    v->seq = ++io->video_seq;
                }
                pthread_mutex_unlock(&io->lock);
                io->gst_buffer_unmap(buf, &map);
            }
            io->gst_mini_object_unref(sample);
        }
        if (len <= 0)
            sleep_ms(8);
    }
    for (int i = 0; i < MAX_VIDEO_PEERS; ++i) {
        if (!d[i].pipe)
            continue;
        io->gst_object_unref(d[i].src);
        io->gst_object_unref(d[i].sink);
        io->gst_element_set_state(d[i].pipe, 1);
        io->gst_object_unref(d[i].pipe);
    }
    pthread_mutex_lock(&io->lock);
    for (int i = 0; i < MAX_VIDEO_PEERS; ++i)
        free(io->video[i].rgba);
    memset(io->video, 0, sizeof(io->video));
    pthread_mutex_unlock(&io->lock);
    free(vp8);
    return NULL;
}

MediaIo *media_io_create(AromaWebRtc *rtc)
{
    MediaIo *io = calloc(1, sizeof(MediaIo));
    if (!io)
        return NULL;
    io->rtc = rtc;
    pthread_mutex_init(&io->lock, NULL);
    load_opus(io);
    load_gst(io);
    return io;
}

void media_io_destroy(MediaIo *io)
{
    if (!io)
        return;
    media_io_stop(io);
    free(io->local_rgba);
    free(io->remote_rgba);
    if (io->opus_lib)
        dlclose(io->opus_lib);
    if (io->gst_app_lib)
        dlclose(io->gst_app_lib);
    if (io->gst_lib)
        dlclose(io->gst_lib);
    if (io->glib_lib)
        dlclose(io->glib_lib);
    pthread_mutex_destroy(&io->lock);
    free(io);
}

void media_io_start(MediaIo *io)
{
    if (!io)
        return;
    pthread_mutex_lock(&io->lock);
    if (io->running) {
        pthread_mutex_unlock(&io->lock);
        return;
    }
    io->running = true;
    io->muted = false;
    io->deafened = false;
    io->camera_enabled = false;
    pthread_mutex_unlock(&io->lock);

    if (pthread_create(&io->capture_thread, NULL, audio_capture_main, io) == 0) {
        if (pthread_create(&io->playback_thread, NULL, audio_playback_main,
                           io) == 0) {
            io->audio_threads_up = true;
        } else {

            pthread_mutex_lock(&io->lock);
            io->running = false;
            pthread_mutex_unlock(&io->lock);
            pthread_join(io->capture_thread, NULL);
            return;
        }
    }
    if (io->gst_ready &&
        pthread_create(&io->video_rx_thread, NULL, video_rx_main, io) == 0) {
        io->video_threads_up = true;
    }
}

void media_io_stop(MediaIo *io)
{
    if (!io)
        return;
    pthread_mutex_lock(&io->lock);
    bool was_running = io->running;
    bool cam_up = io->camera_thread_up;
    io->running = false;
    io->camera_enabled = false;
    io->camera_thread_up = false;
    pthread_mutex_unlock(&io->lock);
    if (!was_running && !cam_up)
        return;
    if (cam_up)
        pthread_join(io->camera_thread, NULL);
    if (io->audio_threads_up) {
        pthread_join(io->capture_thread, NULL);
        pthread_join(io->playback_thread, NULL);
        io->audio_threads_up = false;
    }
    if (io->video_threads_up) {
        pthread_join(io->video_rx_thread, NULL);
        io->video_threads_up = false;
    }
}

void media_io_set_muted(MediaIo *io, bool muted)
{
    if (!io)
        return;
    pthread_mutex_lock(&io->lock);
    io->muted = muted;
    if (muted)
        io->local_audio_level = 0;
    pthread_mutex_unlock(&io->lock);
}

void media_io_set_deafened(MediaIo *io, bool deafened)
{
    if (!io)
        return;
    pthread_mutex_lock(&io->lock);
    io->deafened = deafened;
    pthread_mutex_unlock(&io->lock);
}

bool media_io_set_camera_enabled(MediaIo *io, bool enabled)
{
    if (!io)
        return false;
    if (enabled && !io->gst_ready)
        return false;

    pthread_mutex_lock(&io->lock);
    bool was_up = io->camera_thread_up;
    io->camera_enabled = enabled;
    bool running = io->running;
    pthread_mutex_unlock(&io->lock);

    if (enabled && running && !was_up) {
        if (pthread_create(&io->camera_thread, NULL, camera_main, io) == 0) {
            pthread_mutex_lock(&io->lock);
            io->camera_thread_up = true;
            pthread_mutex_unlock(&io->lock);
        } else {
            pthread_mutex_lock(&io->lock);
            io->camera_enabled = false;
            pthread_mutex_unlock(&io->lock);
            return false;
        }
    } else if (!enabled && was_up) {
        pthread_join(io->camera_thread, NULL);
        pthread_mutex_lock(&io->lock);
        io->camera_thread_up = false;
        pthread_mutex_unlock(&io->lock);
    }
    return true;
}

int media_io_get_local_audio_level(MediaIo *io)
{
    if (!io)
        return 0;
    pthread_mutex_lock(&io->lock);
    int lvl = io->local_audio_level;
    pthread_mutex_unlock(&io->lock);
    return lvl;
}

int media_io_get_peer_audio_level(MediaIo *io, int user_id)
{
    if (!io || user_id <= 0)
        return 0;
    uint64_t now = monotonic_ms();
    int lvl = 0;
    pthread_mutex_lock(&io->lock);
    for (int i = 0; i < MAX_DECODER_SLOTS; ++i) {
        if (io->decoders[i].user_id == user_id &&
            now - io->decoders[i].last_seen_ms < 600) {
            lvl = io->decoders[i].level;
            break;
        }
    }
    pthread_mutex_unlock(&io->lock);
    return lvl;
}

bool media_io_has_audio_device(MediaIo *io)
{
    if (!io)
        return false;
    pthread_mutex_lock(&io->lock);
    bool has = io->has_audio_device;
    pthread_mutex_unlock(&io->lock);
    return has;
}

bool media_io_take_local_video_frame(MediaIo *io, uint64_t *in_out_seq,
                                     uint8_t *out_rgba, int max_bytes,
                                     int *out_w, int *out_h)
{
    if (!io || !in_out_seq || !out_rgba)
        return false;
    bool copied = false;
    pthread_mutex_lock(&io->lock);
    if (io->local_rgba && io->local_seq > *in_out_seq &&
        io->local_bytes > 0 && io->local_bytes <= max_bytes) {
        memcpy(out_rgba, io->local_rgba, (size_t)io->local_bytes);
        *in_out_seq = io->local_seq;
        if (out_w)
            *out_w = io->local_w;
        if (out_h)
            *out_h = io->local_h;
        copied = true;
    }
    pthread_mutex_unlock(&io->lock);
    return copied;
}

bool media_io_take_remote_video_frame(MediaIo *io, uint64_t *in_out_seq,
                                      int *out_user_id, uint8_t *out_rgba,
                                      int max_bytes, int *out_w, int *out_h)
{
    return io && take_peer_frame(io->video, &io->lock, in_out_seq, out_user_id,
                                 out_rgba, max_bytes, out_w, out_h);
}

#endif
#endif
