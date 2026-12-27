#include "voice_note.h"
#include "noise_suppress.h"
#include <stdlib.h>
#include <string.h>
#if defined(__ANDROID__)
#include "android_audio.h"

#include <opus.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <time.h>

#define RATE 16000
#define SAMPLES 320
#define PACKET 80
#define FRAMES (VOICE_NOTE_MAX_MS / 20)
#define BYTES (FRAMES * (PACKET + 1))
#define PLAY_RATE 48000
#define PLAY_SAMPLES 960

static const char B64[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static AndroidRecorder *s_recorder;
static pthread_t rec_thread;
static atomic_bool rec_run, rec_full, playing, play_stop;
static bool active;
static unsigned char rec[BYTES], play[BYTES];
static size_t rec_len, play_len;
static pthread_t play_thread;
static bool play_joinable;
static atomic_int play_ms;
static int play_from;
static int rec_frames;

static uint64_t voice_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void *record(void *arg)
{
    (void)arg;
    int err = 0;
    OpusEncoder *e =
        opus_encoder_create(RATE, 1, OPUS_APPLICATION_VOIP, &err);
    if (e && err == OPUS_OK) {
        opus_encoder_ctl(e, OPUS_SET_BITRATE(24000));
        opus_encoder_ctl(e, OPUS_SET_COMPLEXITY(5));
        opus_encoder_ctl(e, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
    }
    int16_t pcm[SAMPLES];
    NoiseSuppressor *ns = ns_create(RATE);
    while (e && s_recorder &&
           atomic_load_explicit(&rec_run, memory_order_acquire) &&
           rec_frames < FRAMES) {
        size_t got =
            android_recorder_read(s_recorder, pcm, SAMPLES, 50);
        if (got < SAMPLES)
            continue;
        ns_process(ns, pcm, SAMPLES);
        if (rec_len + 1 + PACKET > BYTES)
            break;
        int n = opus_encode(e, pcm, SAMPLES, rec + rec_len + 1, PACKET);
        if (n <= 0)
            break;
        rec[rec_len] = (unsigned char)n;
        rec_len += (size_t)n + 1;
        ++rec_frames;
    }
    ns_destroy(ns);
    if (e)
        opus_encoder_destroy(e);
    atomic_store_explicit(&rec_full, true, memory_order_release);
    return NULL;
}

bool voice_note_start(void)
{
    if (active)
        return false;
    AndroidRecorder *r = android_recorder_open(RATE);
    if (!r)
        return false;
    s_recorder = r;
    rec_len = 0;
    rec_frames = 0;
    atomic_store_explicit(&rec_full, false, memory_order_release);
    atomic_store_explicit(&rec_run, true, memory_order_release);
    if (pthread_create(&rec_thread, NULL, record, NULL) != 0) {
        atomic_store_explicit(&rec_run, false, memory_order_release);
        android_recorder_close(r);
        s_recorder = NULL;
        return false;
    }
    active = true;
    return true;
}

bool voice_note_recording(void) { return active; }
bool voice_note_full(void)
{
    return active &&
           atomic_load_explicit(&rec_full, memory_order_acquire);
}

char *voice_note_stop(int *ms)
{
    if (!active)
        return NULL;
    atomic_store_explicit(&rec_run, false, memory_order_release);
    pthread_join(rec_thread, NULL);
    active = false;
    if (s_recorder) {
        android_recorder_close(s_recorder);
        s_recorder = NULL;
    }
    if (ms)
        *ms = rec_frames * 20;
    if (rec_frames < 15) {
        rec_len = 0;
        rec_frames = 0;
        return NULL;
    }
    char *out = malloc((rec_len + 2) / 3 * 4 + 1), *o = out;
    if (!out)
        return NULL;
    for (size_t i = 0; i < rec_len; i += 3) {
        uint32_t v = (uint32_t)rec[i] << 16;
        if (i + 1 < rec_len)
            v |= (uint32_t)rec[i + 1] << 8;
        if (i + 2 < rec_len)
            v |= rec[i + 2];
        *o++ = B64[v >> 18];
        *o++ = B64[(v >> 12) & 63];
        *o++ = i + 1 < rec_len ? B64[(v >> 6) & 63] : '=';
        *o++ = i + 2 < rec_len ? B64[v & 63] : '=';
    }
    *o = '\0';
    return out;
}

void voice_note_cancel(void) { free(voice_note_stop(NULL)); }

static void *playback(void *arg)
{
    (void)arg;
    int err = 0;
    OpusDecoder *d = opus_decoder_create(PLAY_RATE, 1, &err);
    if (d && err != OPUS_OK) {
        opus_decoder_destroy(d);
        d = NULL;
    }
    bool out_ok = d && android_audio_output_open(PLAY_RATE, 1);
    int16_t pcm[PLAY_SAMPLES];
    int ms = 0;
    int first_ms = 0;
    uint64_t start = 0;
    bool wrote = false;
    for (size_t i = 0;
         d && out_ok &&
         !atomic_load_explicit(&play_stop, memory_order_acquire) &&
         i < play_len;
         i += (size_t)play[i] + 1) {
        if (play[i] == 0 || i + 1 + play[i] > play_len)
            break;
        ms += 20;
        if (ms <= play_from)
            continue;
        int n = opus_decode(d, play + i + 1, play[i], pcm, PLAY_SAMPLES, 0);
        if (n <= 0)
            break;
        if (!wrote) {
            wrote = true;
            start = voice_now_ms();
            first_ms = ms;
        }

        int target = ms - first_ms - 100;
        if (target > 0) {
            while (!atomic_load_explicit(&play_stop, memory_order_acquire)) {
                uint64_t now = voice_now_ms();
                uint64_t due = start + (uint64_t)target;
                if (now >= due)
                    break;
                uint64_t remain = due - now;
                if (remain > 20)
                    remain = 20;
                struct timespec ts = { 0, (long)remain * 1000000L };
                nanosleep(&ts, NULL);
            }
        }
        if (atomic_load_explicit(&play_stop, memory_order_acquire))
            break;
        android_audio_output_write(pcm, (size_t)n);
        int pos = ms - 100;
        if (pos < play_from)
            pos = play_from;
        atomic_store_explicit(&play_ms, pos, memory_order_release);
    }
    if (out_ok) {
        if (atomic_load_explicit(&play_stop, memory_order_acquire)) {
            android_audio_output_flush();
        } else if (wrote) {

            uint64_t end = voice_now_ms() + 140;
            while (!atomic_load_explicit(&play_stop, memory_order_acquire) &&
                   voice_now_ms() < end) {
                struct timespec ts = { 0, 5 * 1000 * 1000 };
                nanosleep(&ts, NULL);
            }
            if (atomic_load_explicit(&play_stop, memory_order_acquire))
                android_audio_output_flush();
        }
        android_audio_output_close();
    }
    if (d)
        opus_decoder_destroy(d);
    atomic_store_explicit(&playing, false, memory_order_release);
    return NULL;
}

void voice_note_halt(void)
{
    if (!play_joinable)
        return;
    atomic_store_explicit(&play_stop, true, memory_order_release);
    pthread_join(play_thread, NULL);
    play_joinable = false;
    atomic_store_explicit(&playing, false, memory_order_release);
}

bool voice_note_playing(void)
{
    return atomic_load_explicit(&playing, memory_order_acquire);
}

int voice_note_position(void)
{
    return atomic_load_explicit(&play_ms, memory_order_acquire);
}

void voice_note_play(const char *s, int from_ms)
{
    voice_note_halt();
    if (!s)
        return;
    uint32_t v = 0;
    play_len = 0;
    int bits = 0;
    for (; *s && *s != '=' && play_len < BYTES; ++s) {
        const char *p = strchr(B64, *s);
        if (!p)
            return;
        v = (v << 6) | (uint32_t)(p - B64);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            play[play_len++] = (unsigned char)(v >> bits);
        }
    }
    if (play_len == 0)
        return;
    atomic_store_explicit(&play_stop, false, memory_order_release);
    play_from = from_ms > 0 ? from_ms : 0;
    atomic_store_explicit(&play_ms, play_from, memory_order_release);
    atomic_store_explicit(&playing, true, memory_order_release);
    play_joinable = pthread_create(&play_thread, NULL, playback, NULL) == 0;
    if (!play_joinable)
        atomic_store_explicit(&playing, false, memory_order_release);
}
#elif defined(_WIN32)
#include "audio_devices.h"
#include "win_audio.h"

#include <opus.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <time.h>

#define RATE 16000
#define SAMPLES 320
#define PACKET 80
#define FRAMES (VOICE_NOTE_MAX_MS / 20)
#define BYTES (FRAMES * (PACKET + 1))

static const char B64[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static pthread_t rec_thread;
static atomic_bool rec_run, rec_full, playing, play_stop;
static bool active;
static unsigned char rec[BYTES], play[BYTES];
static size_t rec_len, play_len;
static pthread_t play_thread;
static bool play_joinable;
static atomic_int play_ms;
static int play_from;
static int rec_frames;

static void *voice_record_win(void *arg)
{
    WinCapture *cap = (WinCapture *)arg;
    int err = 0;
    OpusEncoder *e = opus_encoder_create(RATE, 1, OPUS_APPLICATION_VOIP, &err);
    if (e && err == OPUS_OK) {
        opus_encoder_ctl(e, OPUS_SET_BITRATE(24000));
        opus_encoder_ctl(e, OPUS_SET_COMPLEXITY(5));
        opus_encoder_ctl(e, OPUS_SET_SIGNAL(OPUS_SIGNAL_VOICE));
    } else {
        if (e)
            opus_encoder_destroy(e);
        e = NULL;
    }
    int16_t pcm[SAMPLES];
    NoiseSuppressor *ns = ns_create(RATE);
    while (e && cap &&
           atomic_load_explicit(&rec_run, memory_order_acquire) &&
           rec_frames < FRAMES) {
        size_t got = win_audio_capture_read(cap, pcm, SAMPLES, 100);
        if (!atomic_load_explicit(&rec_run, memory_order_acquire))
            break;
        if (got < SAMPLES)
            continue;
        ns_process(ns, pcm, SAMPLES);
        if (rec_len + 1 + PACKET > BYTES)
            break;
        int n = opus_encode(e, pcm, SAMPLES, rec + rec_len + 1, PACKET);
        if (n <= 0)
            break;
        rec[rec_len] = (unsigned char)n;
        rec_len += (size_t)n + 1;
        ++rec_frames;
    }
    ns_destroy(ns);
    if (e)
        opus_encoder_destroy(e);
    if (cap)
        win_audio_capture_close(cap);
    atomic_store_explicit(&rec_full, true, memory_order_release);
    return NULL;
}

bool voice_note_start(void)
{
    if (active)
        return false;
    WinCapture *cap = win_audio_capture_open(
        RATE, 1, audio_input_selected_index(), SAMPLES);
    if (!cap)
        return false;
    rec_len = 0;
    rec_frames = 0;
    atomic_store_explicit(&rec_full, false, memory_order_release);
    atomic_store_explicit(&rec_run, true, memory_order_release);
    if (pthread_create(&rec_thread, NULL, voice_record_win, cap) != 0) {
        atomic_store_explicit(&rec_run, false, memory_order_release);
        win_audio_capture_close(cap);
        return false;
    }
    active = true;
    return true;
}

bool voice_note_recording(void) { return active; }
bool voice_note_full(void)
{
    return active && atomic_load_explicit(&rec_full, memory_order_acquire);
}

char *voice_note_stop(int *ms)
{
    if (!active)
        return NULL;
    atomic_store_explicit(&rec_run, false, memory_order_release);
    pthread_join(rec_thread, NULL);
    active = false;
    if (ms)
        *ms = rec_frames * 20;
    if (rec_frames < 15) {
        rec_len = 0;
        rec_frames = 0;
        return NULL;
    }
    char *out = malloc((rec_len + 2) / 3 * 4 + 1);
    if (!out)
        return NULL;
    char *o = out;
    for (size_t i = 0; i < rec_len; i += 3) {
        uint32_t v = (uint32_t)rec[i] << 16;
        if (i + 1 < rec_len)
            v |= (uint32_t)rec[i + 1] << 8;
        if (i + 2 < rec_len)
            v |= rec[i + 2];
        *o++ = B64[v >> 18];
        *o++ = B64[(v >> 12) & 63];
        *o++ = i + 1 < rec_len ? B64[(v >> 6) & 63] : '=';
        *o++ = i + 2 < rec_len ? B64[v & 63] : '=';
    }
    *o = '\0';
    return out;
}

void voice_note_cancel(void) { free(voice_note_stop(NULL)); }

static void *voice_playback_win(void *arg)
{
    (void)arg;
    int err = 0;
    OpusDecoder *d = opus_decoder_create(RATE, 1, &err);
    if (d && err != OPUS_OK) {
        opus_decoder_destroy(d);
        d = NULL;
    }
    WinPlayback *pb =
        d ? win_audio_play_open(RATE, 1, audio_output_selected_index()) : NULL;
    int16_t pcm[SAMPLES];
    int ms = 0;
    for (size_t i = 0;
         d && pb && !atomic_load_explicit(&play_stop, memory_order_acquire) &&
         i < play_len;
         i += (size_t)play[i] + 1) {
        if (play[i] == 0 || i + 1 + play[i] > play_len)
            break;
        ms += 20;
        if (ms <= play_from)
            continue;
        int n = opus_decode(d, play + i + 1, play[i], pcm, SAMPLES, 0);
        if (n <= 0)
            break;
        if (!win_audio_play_write(pb, pcm, (size_t)n))
            break;
        int pos = ms - 100;
        if (pos < play_from)
            pos = play_from;
        atomic_store_explicit(&play_ms, pos, memory_order_release);
    }
    if (pb) {
        if (atomic_load_explicit(&play_stop, memory_order_acquire))
            win_audio_play_flush(pb);
        else
            win_audio_play_drain(pb);
        win_audio_play_close(pb);
    }
    if (d)
        opus_decoder_destroy(d);
    atomic_store_explicit(&playing, false, memory_order_release);
    return NULL;
}

void voice_note_halt(void)
{
    if (!play_joinable)
        return;
    atomic_store_explicit(&play_stop, true, memory_order_release);
    pthread_join(play_thread, NULL);
    play_joinable = false;
    atomic_store_explicit(&playing, false, memory_order_release);
}

bool voice_note_playing(void)
{
    return atomic_load_explicit(&playing, memory_order_acquire);
}

int voice_note_position(void)
{
    return atomic_load_explicit(&play_ms, memory_order_acquire);
}

void voice_note_play(const char *s, int from_ms)
{
    voice_note_halt();
    if (!s)
        return;
    uint32_t v = 0;
    play_len = 0;
    int bits = 0;
    for (; *s && *s != '=' && play_len < BYTES; ++s) {
        const char *p = strchr(B64, *s);
        if (!p)
            return;
        v = (v << 6) | (uint32_t)(p - B64);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            play[play_len++] = (unsigned char)(v >> bits);
        }
    }
    if (play_len == 0)
        return;
    atomic_store_explicit(&play_stop, false, memory_order_release);
    play_from = from_ms > 0 ? from_ms : 0;
    atomic_store_explicit(&play_ms, play_from, memory_order_release);
    atomic_store_explicit(&playing, true, memory_order_release);
    play_joinable =
        pthread_create(&play_thread, NULL, voice_playback_win, NULL) == 0;
    if (!play_joinable)
        atomic_store_explicit(&playing, false, memory_order_release);
}
#elif !defined(__EMSCRIPTEN__) && !defined(_WIN32)
#include <dlfcn.h>
#include <pthread.h>
#include <pulse/simple.h>
#include <stdatomic.h>
#include <stdint.h>

#define RATE 16000
#define SAMPLES 320
#define PACKET 80
#define FRAMES (VOICE_NOTE_MAX_MS / 20)
#define BYTES (FRAMES * (PACKET + 1))

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static void *(*enc_new)(int32_t, int, int, int *);
static int32_t (*enc)(void *, const int16_t *, int, unsigned char *, int32_t);
static void (*enc_free)(void *);
static void *(*dec_new)(int32_t, int, int *);
static int (*dec)(void *, const unsigned char *, int32_t, int16_t *, int, int);
static void (*dec_free)(void *);

static pthread_t rec_thread;
static atomic_bool rec_run, rec_full, playing, play_stop;
static bool active;
static unsigned char rec[BYTES], play[BYTES];
static size_t rec_len, play_len;
static pthread_t play_thread;
static bool play_joinable;
static atomic_int play_ms;
static int play_from;
static int rec_frames;
static const pa_sample_spec SPEC = {PA_SAMPLE_S16LE, RATE, 1};

static bool load(void)
{
    static bool ready;
    if (ready) return true;
    void *l = dlopen("libopus.so.0", RTLD_LAZY);
    if (!l) return false;
    *(void **)&enc_new = dlsym(l, "opus_encoder_create");
    *(void **)&enc = dlsym(l, "opus_encode");
    *(void **)&enc_free = dlsym(l, "opus_encoder_destroy");
    *(void **)&dec_new = dlsym(l, "opus_decoder_create");
    *(void **)&dec = dlsym(l, "opus_decode");
    *(void **)&dec_free = dlsym(l, "opus_decoder_destroy");
    return ready = enc_new && enc && enc_free && dec_new && dec && dec_free;
}

static void *record(void *arg)
{
    pa_simple *pa = arg;
    int err = 0;
    void *e = enc_new(RATE, 1, 2048 , &err);
    int16_t pcm[SAMPLES];
    NoiseSuppressor *ns = ns_create(RATE);
    while (e && rec_run && rec_frames < FRAMES &&
           pa_simple_read(pa, pcm, sizeof(pcm), &err) >= 0) {
        ns_process(ns, pcm, SAMPLES);
        int n = enc(e, pcm, SAMPLES, rec + rec_len + 1, PACKET);
        if (n <= 0) break;
        rec[rec_len] = (unsigned char)n;
        rec_len += (size_t)n + 1;
        ++rec_frames;
    }
    ns_destroy(ns);
    rec_full = true;
    if (e) enc_free(e);
    pa_simple_free(pa);
    return NULL;
}

bool voice_note_start(void)
{
    if (active || !load()) return false;
    pa_buffer_attr attr = {(uint32_t)-1, (uint32_t)-1, (uint32_t)-1,
                           (uint32_t)-1, SAMPLES * 2};
    pa_simple *pa = pa_simple_new(NULL, "Ember", PA_STREAM_RECORD, NULL,
                                  "Voice message", &SPEC, NULL, &attr, NULL);
    if (!pa) return false;
    rec_len = 0;
    rec_frames = 0;
    rec_full = false;
    rec_run = true;
    if (pthread_create(&rec_thread, NULL, record, pa)) {
        pa_simple_free(pa);
        return false;
    }
    return active = true;
}

bool voice_note_recording(void) { return active; }
bool voice_note_full(void) { return active && rec_full; }

char *voice_note_stop(int *ms)
{
    if (!active) return NULL;
    rec_run = false;
    pthread_join(rec_thread, NULL);
    active = false;
    if (ms) *ms = rec_frames * 20;
    if (rec_frames < 15) return NULL;
    char *out = malloc((rec_len + 2) / 3 * 4 + 1), *o = out;
    if (!out) return NULL;
    for (size_t i = 0; i < rec_len; i += 3) {
        uint32_t v = (uint32_t)rec[i] << 16;
        if (i + 1 < rec_len) v |= (uint32_t)rec[i + 1] << 8;
        if (i + 2 < rec_len) v |= rec[i + 2];
        *o++ = B64[v >> 18];
        *o++ = B64[(v >> 12) & 63];
        *o++ = i + 1 < rec_len ? B64[(v >> 6) & 63] : '=';
        *o++ = i + 2 < rec_len ? B64[v & 63] : '=';
    }
    *o = '\0';
    return out;
}

void voice_note_cancel(void) { free(voice_note_stop(NULL)); }

static void *playback(void *arg)
{
    (void)arg;
    int err = 0;
    void *d = dec_new(RATE, 1, &err);

    pa_buffer_attr attr = {(uint32_t)-1, SAMPLES * 10, (uint32_t)-1,
                           (uint32_t)-1, (uint32_t)-1};
    pa_simple *pa = pa_simple_new(NULL, "Ember", PA_STREAM_PLAYBACK, NULL,
                                  "Voice message", &SPEC, NULL, &attr, NULL);
    int16_t pcm[SAMPLES];
    int ms = 0;
    for (size_t i = 0; d && pa && !play_stop && i < play_len; i += play[i] + 1) {
        if (i + 1 + play[i] > play_len) break;
        ms += 20;
        if (ms <= play_from) continue;
        int n = dec(d, play + i + 1, play[i], pcm, SAMPLES, 0);
        if (n <= 0 || pa_simple_write(pa, pcm, (size_t)n * 2, &err) < 0) break;
        play_ms = ms - 100 > play_from ? ms - 100 : play_from;
    }
    if (pa) {
        if (play_stop) pa_simple_flush(pa, &err);
        else pa_simple_drain(pa, &err);
        pa_simple_free(pa);
    }
    if (d) dec_free(d);
    playing = false;
    return NULL;
}

void voice_note_halt(void)
{
    if (!play_joinable) return;
    play_stop = true;
    pthread_join(play_thread, NULL);
    play_joinable = false;
}

bool voice_note_playing(void) { return playing; }
int voice_note_position(void) { return play_ms; }

void voice_note_play(const char *s, int from_ms)
{
    voice_note_halt();
    if (!s || !load()) return;
    uint32_t v = 0;
    play_len = 0;
    for (int bits = 0; *s && *s != '=' && play_len < BYTES; ++s) {
        const char *p = strchr(B64, *s);
        if (!p) return;
        v = (v << 6) | (uint32_t)(p - B64);
        if ((bits += 6) >= 8) play[play_len++] = (unsigned char)(v >> (bits -= 8));
    }
    play_stop = false;
    play_from = from_ms;
    play_ms = from_ms;
    playing = true;
    play_joinable = !pthread_create(&play_thread, NULL, playback, NULL);
    if (!play_joinable) playing = false;
}
#else
bool voice_note_start(void) { return false; }
bool voice_note_recording(void) { return false; }
bool voice_note_full(void) { return false; }
char *voice_note_stop(int *ms) { (void)ms; return NULL; }
void voice_note_cancel(void) {}
void voice_note_play(const char *b64, int from_ms) { (void)b64; (void)from_ms; }
void voice_note_halt(void) {}
bool voice_note_playing(void) { return false; }
int voice_note_position(void) { return 0; }
#endif
