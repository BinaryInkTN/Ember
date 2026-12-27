#include "ringtone.h"
#include "ringtone_data.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#ifdef __ANDROID__
#include "android_audio.h"
#elif defined(_WIN32)
#include "audio_devices.h"
#include "win_audio.h"
#elif !defined(__EMSCRIPTEN__)
#include <pulse/simple.h>
#include <pulse/error.h>
#endif

#define RING_CHUNK 480
#define RING_PAUSE_SAMPLES (RINGTONE_SAMPLE_RATE)

static atomic_bool g_ring_running;
static pthread_t g_ring_thread;
static pthread_mutex_t g_ring_lock = PTHREAD_MUTEX_INITIALIZER;
static bool g_ring_started;

static void fill_ring_chunk(int16_t *pcm, int frames, size_t *pos)
{
    size_t total = RINGTONE_PCM_SAMPLES + RING_PAUSE_SAMPLES;
    for (int i = 0; i < frames; ++i) {
        size_t p = *pos;
        pcm[i] = (p < RINGTONE_PCM_SAMPLES) ? RINGTONE_PCM[p] : 0;
        *pos = (p + 1 < total) ? (p + 1) : 0;
    }
}

static void *ring_worker(void *arg)
{
    (void)arg;
    int16_t pcm[RING_CHUNK];
    size_t pos = 0;
#ifdef __ANDROID__
    if (!android_audio_output_open(RINGTONE_SAMPLE_RATE, 1))
        return NULL;
    while (atomic_load_explicit(&g_ring_running, memory_order_acquire)) {
        fill_ring_chunk(pcm, RING_CHUNK, &pos);
        android_audio_output_write(pcm, RING_CHUNK);
        struct timespec ts = {0, 20000000L};
        nanosleep(&ts, NULL);
    }
    android_audio_output_flush();
    android_audio_output_close();
#elif defined(_WIN32)
    WinPlayback *play =
        win_audio_play_open(RINGTONE_SAMPLE_RATE, 1,
                            audio_output_selected_index());
    if (!play)
        return NULL;
    while (atomic_load_explicit(&g_ring_running, memory_order_acquire)) {
        fill_ring_chunk(pcm, RING_CHUNK, &pos);
        if (!win_audio_play_write(play, pcm, RING_CHUNK))
            break;
    }
    if (atomic_load_explicit(&g_ring_running, memory_order_acquire))
        win_audio_play_drain(play);
    else
        win_audio_play_flush(play);
    win_audio_play_close(play);
#elif !defined(__EMSCRIPTEN__)
    pa_sample_spec ss = {PA_SAMPLE_S16LE, RINGTONE_SAMPLE_RATE, 1};
    int err = 0;
    pa_simple *pa = pa_simple_new(NULL, "Ember", PA_STREAM_PLAYBACK, NULL,
                                  "Ringtone", &ss, NULL, NULL, &err);
    if (!pa)
        return NULL;
    while (atomic_load_explicit(&g_ring_running, memory_order_acquire)) {
        fill_ring_chunk(pcm, RING_CHUNK, &pos);
        if (pa_simple_write(pa, pcm, sizeof(pcm), &err) < 0)
            break;
    }
    pa_simple_drain(pa, NULL);
    pa_simple_free(pa);
#endif
    return NULL;
}

void ringtone_start(void)
{
#if !defined(__EMSCRIPTEN__)
    pthread_mutex_lock(&g_ring_lock);
    if (g_ring_started) {
        pthread_mutex_unlock(&g_ring_lock);
        return;
    }
    atomic_store_explicit(&g_ring_running, true, memory_order_release);
    if (pthread_create(&g_ring_thread, NULL, ring_worker, NULL) == 0)
        g_ring_started = true;
    else
        atomic_store_explicit(&g_ring_running, false, memory_order_release);
    pthread_mutex_unlock(&g_ring_lock);
#endif
}

void ringtone_stop(void)
{
#if !defined(__EMSCRIPTEN__)
    pthread_mutex_lock(&g_ring_lock);
    if (!g_ring_started) {
        pthread_mutex_unlock(&g_ring_lock);
        return;
    }
    atomic_store_explicit(&g_ring_running, false, memory_order_release);
    pthread_t th = g_ring_thread;
    g_ring_started = false;
    pthread_mutex_unlock(&g_ring_lock);
    pthread_join(th, NULL);
#endif
}
