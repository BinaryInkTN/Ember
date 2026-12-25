#include "aec.h"
#include <math.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <speex/speex_echo.h>
#include <speex/speex_preprocess.h>

#define REF_RATE 48000
#define RING 32768
#define RING_MAX 4800
#define RING_SLACK 1440
#define TAIL_MS 250
#define MAX_HOP 480
#define DEC_TAPS 16
#define HPF_HZ 80.0f
#define PI_F 3.14159265358979f

static int16_t g_ring[RING];
static atomic_uint g_ring_wr;
static atomic_uint g_ring_rd;
static atomic_uint g_ring_block;
static atomic_bool g_aec_enabled = true;

void aec_set_enabled(bool enabled)
{
    atomic_store_explicit(&g_aec_enabled, enabled, memory_order_release);
}

bool aec_is_enabled(void)
{
    return atomic_load_explicit(&g_aec_enabled, memory_order_acquire);
}

void aec_far_end(const int16_t *pcm, size_t samples)
{
    if (!pcm || samples == 0)
        return;
    unsigned block = samples < RING / 2 ? (unsigned)samples : RING / 2;
    unsigned prev_block = atomic_load_explicit(&g_ring_block, memory_order_relaxed);
    if (block > prev_block)
        atomic_store_explicit(&g_ring_block, block, memory_order_relaxed);
    unsigned w = atomic_load_explicit(&g_ring_wr, memory_order_relaxed);
    unsigned r = atomic_load_explicit(&g_ring_rd, memory_order_acquire);
    for (size_t i = 0; i < samples && w - r < RING; ++i)
        g_ring[w++ % RING] = pcm[i];
    atomic_store_explicit(&g_ring_wr, w, memory_order_release);
}

struct Aec {
    int rate;
    int hop;
    int dec;
    int ntaps;
    SpeexEchoState *echo;
    SpeexPreprocessState *prep;
    float hp_b, hp_a1, hp_a2, hp_z1, hp_z2;
    float taps[DEC_TAPS * 6];
    float dec_hist[DEC_TAPS * 6];
    int16_t ref_buf[MAX_HOP];
    int16_t out_buf[MAX_HOP];
};

static void highpass(Aec *a, int16_t *pcm, int n)
{
    for (int i = 0; i < n; ++i) {
        float in = (float)pcm[i];
        float out = a->hp_b * in + a->hp_z1;
        a->hp_z1 = -2.0f * a->hp_b * in - a->hp_a1 * out + a->hp_z2;
        a->hp_z2 = a->hp_b * in - a->hp_a2 * out;
        if (out > 32767.0f)
            out = 32767.0f;
        else if (out < -32768.0f)
            out = -32768.0f;
        pcm[i] = (int16_t)lrintf(out);
    }
}

static void pull_reference(Aec *a, int16_t *out)
{
    unsigned r = atomic_load_explicit(&g_ring_rd, memory_order_relaxed);
    unsigned w = atomic_load_explicit(&g_ring_wr, memory_order_acquire);
    unsigned need = (unsigned)(a->hop * a->dec);

    unsigned limit = atomic_load_explicit(&g_ring_block, memory_order_relaxed) +
                     RING_SLACK;
    if (limit < RING_MAX)
        limit = RING_MAX;
    if (w - r > limit + need)
        r = w - limit - need;

    if (a->dec == 1) {
        for (int i = 0; i < a->hop; ++i)
            out[i] = (r != w) ? g_ring[r++ % RING] : 0;
    } else {
        for (int i = 0; i < a->hop; ++i) {
            memmove(a->dec_hist, a->dec_hist + a->dec,
                    (size_t)(a->ntaps - a->dec) * sizeof(float));
            for (int j = 0; j < a->dec; ++j)
                a->dec_hist[a->ntaps - a->dec + j] =
                    (r != w) ? (float)g_ring[r++ % RING] : 0.0f;
            float v = 0.0f;
            for (int j = 0; j < a->ntaps; ++j)
                v += a->taps[j] * a->dec_hist[j];
            if (v > 32767.0f)
                v = 32767.0f;
            else if (v < -32768.0f)
                v = -32768.0f;
            out[i] = (int16_t)lrintf(v);
        }
    }
    atomic_store_explicit(&g_ring_rd, r, memory_order_release);
}

Aec *aec_create(int capture_rate_hz)
{
    if (capture_rate_hz < 8000 || capture_rate_hz > REF_RATE ||
        REF_RATE % capture_rate_hz != 0 || capture_rate_hz % 100 != 0)
        return NULL;

    Aec *a = calloc(1, sizeof(*a));
    if (!a)
        return NULL;

    a->rate = capture_rate_hz;
    a->hop = capture_rate_hz / 100;
    a->dec = REF_RATE / capture_rate_hz;
    a->ntaps = a->dec > 1 ? DEC_TAPS * a->dec : 1;

    int tail_len = (capture_rate_hz * TAIL_MS) / 1000;
    a->echo = speex_echo_state_init(a->hop, tail_len);
    if (!a->echo) {
        free(a);
        return NULL;
    }
    speex_echo_ctl(a->echo, SPEEX_ECHO_SET_SAMPLING_RATE, &a->rate);

    a->prep = speex_preprocess_state_init(a->hop, a->rate);
    if (!a->prep) {
        speex_echo_state_destroy(a->echo);
        free(a);
        return NULL;
    }
    speex_preprocess_ctl(a->prep, SPEEX_PREPROCESS_SET_ECHO_STATE, a->echo);

    int denoise = 0;
    int agc = 0;
    int echo_suppress = -40;
    int echo_suppress_active = -15;
    speex_preprocess_ctl(a->prep, SPEEX_PREPROCESS_SET_DENOISE, &denoise);
    speex_preprocess_ctl(a->prep, SPEEX_PREPROCESS_SET_AGC, &agc);
    speex_preprocess_ctl(a->prep, SPEEX_PREPROCESS_SET_ECHO_SUPPRESS, &echo_suppress);
    speex_preprocess_ctl(a->prep, SPEEX_PREPROCESS_SET_ECHO_SUPPRESS_ACTIVE, &echo_suppress_active);

    float k = tanf(PI_F * HPF_HZ / (float)capture_rate_hz);
    float n = 1.0f / (1.0f + sqrtf(2.0f) * k + k * k);
    a->hp_b = n;
    a->hp_a1 = 2.0f * (k * k - 1.0f) * n;
    a->hp_a2 = (1.0f - sqrtf(2.0f) * k + k * k) * n;

    float sum = 0.0f;
    for (int i = 0; i < a->ntaps; ++i) {
        float t = (float)i - (float)(a->ntaps - 1) / 2.0f;
        float v = 1.0f;
        if (a->dec > 1) {
            float p = PI_F * t * 0.9f / (float)a->dec;
            v = (p == 0.0f ? 1.0f : sinf(p) / p) *
                (0.54f - 0.46f * cosf(2.0f * PI_F * (float)i /
                                      (float)(a->ntaps - 1)));
        }
        a->taps[i] = v;
        sum += v;
    }
    for (int i = 0; i < a->ntaps; ++i)
        a->taps[i] /= sum;

    atomic_store(&g_ring_rd, atomic_load(&g_ring_wr));
    atomic_store(&g_ring_block, 0);
    return a;
}

void aec_destroy(Aec *aec)
{
    if (!aec)
        return;
    if (aec->prep)
        speex_preprocess_state_destroy(aec->prep);
    if (aec->echo)
        speex_echo_state_destroy(aec->echo);
    free(aec);
}

void aec_process(Aec *aec, int16_t *pcm, size_t samples)
{
    if (!aec || !pcm || samples == 0 || !aec_is_enabled())
        return;
    size_t hop = (size_t)aec->hop;
    for (size_t i = 0; i + hop <= samples; i += hop) {
        int16_t *frame = pcm + i;
        highpass(aec, frame, aec->hop);
        pull_reference(aec, aec->ref_buf);
        speex_echo_cancellation(aec->echo, frame, aec->ref_buf, aec->out_buf);
        speex_preprocess_run(aec->prep, aec->out_buf);
        memcpy(frame, aec->out_buf, hop * sizeof(int16_t));
    }
}
