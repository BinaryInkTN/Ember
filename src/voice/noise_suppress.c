#include "noise_suppress.h"
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "rnnoise.h"
#include <speex/speex_resampler.h>

static atomic_bool g_ns_enabled = true;

void ns_set_enabled(bool enabled)
{
    atomic_store_explicit(&g_ns_enabled, enabled, memory_order_release);
}

bool ns_is_enabled(void)
{
    return atomic_load_explicit(&g_ns_enabled, memory_order_acquire);
}

#define RNN_RATE 48000
#define RNN_FRAME 480

struct NoiseSuppressor {
    int rate;
    int hop;
    DenoiseState *rnn;
    SpeexResamplerState *up;
    SpeexResamplerState *down;
    float in_f[RNN_FRAME];
    float out_f[RNN_FRAME];
    int16_t resamp_in[RNN_FRAME];
    int16_t resamp_out[RNN_FRAME];
};

NoiseSuppressor *ns_create(int sample_rate_hz)
{
    if (sample_rate_hz < 8000 || sample_rate_hz > 48000)
        return NULL;

    NoiseSuppressor *s = calloc(1, sizeof(*s));
    if (!s)
        return NULL;

    s->rate = sample_rate_hz;
    s->hop = sample_rate_hz / 100;
    s->rnn = rnnoise_create(NULL);
    if (!s->rnn) {
        free(s);
        return NULL;
    }

    if (sample_rate_hz != RNN_RATE) {
        int err = 0;
        s->up = speex_resampler_init(1, (spx_uint32_t)sample_rate_hz,
                                     (spx_uint32_t)RNN_RATE, 3, &err);
        if (!s->up || err != RESAMPLER_ERR_SUCCESS) {
            rnnoise_destroy(s->rnn);
            free(s);
            return NULL;
        }
        s->down = speex_resampler_init(1, (spx_uint32_t)RNN_RATE,
                                       (spx_uint32_t)sample_rate_hz, 3, &err);
        if (!s->down || err != RESAMPLER_ERR_SUCCESS) {
            speex_resampler_destroy(s->up);
            rnnoise_destroy(s->rnn);
            free(s);
            return NULL;
        }
    }

    return s;
}

void ns_destroy(NoiseSuppressor *ns)
{
    if (!ns)
        return;
    if (ns->down)
        speex_resampler_destroy(ns->down);
    if (ns->up)
        speex_resampler_destroy(ns->up);
    if (ns->rnn)
        rnnoise_destroy(ns->rnn);
    free(ns);
}

static void process_hop(NoiseSuppressor *s, int16_t *pcm)
{
    if (s->rate == RNN_RATE) {
        for (int i = 0; i < RNN_FRAME; ++i)
            s->in_f[i] = (float)pcm[i];
        (void)rnnoise_process_frame(s->rnn, s->out_f, s->in_f);
        for (int i = 0; i < RNN_FRAME; ++i) {
            float v = s->out_f[i];
            if (v > 32767.0f)
                v = 32767.0f;
            else if (v < -32768.0f)
                v = -32768.0f;
            pcm[i] = (int16_t)lrintf(v);
        }
    } else {
        spx_uint32_t in_len = (spx_uint32_t)s->hop;
        spx_uint32_t out_len = RNN_FRAME;
        speex_resampler_process_int(s->up, 0, pcm, &in_len,
                                    s->resamp_in, &out_len);
        for (spx_uint32_t i = out_len; i < RNN_FRAME; ++i)
            s->resamp_in[i] = 0;
        for (int i = 0; i < RNN_FRAME; ++i)
            s->in_f[i] = (float)s->resamp_in[i];
        (void)rnnoise_process_frame(s->rnn, s->out_f, s->in_f);
        for (int i = 0; i < RNN_FRAME; ++i) {
            float v = s->out_f[i];
            if (v > 32767.0f)
                v = 32767.0f;
            else if (v < -32768.0f)
                v = -32768.0f;
            s->resamp_out[i] = (int16_t)lrintf(v);
        }
        in_len = RNN_FRAME;
        out_len = (spx_uint32_t)s->hop;
        speex_resampler_process_int(s->down, 0, s->resamp_out, &in_len,
                                    pcm, &out_len);
    }
}

void ns_process(NoiseSuppressor *ns, int16_t *pcm, size_t samples)
{
    if (!ns || !pcm || samples == 0 || ns->hop <= 0 || !ns_is_enabled())
        return;
    size_t hop = (size_t)ns->hop;
    for (size_t i = 0; i + hop <= samples; i += hop)
        process_hop(ns, pcm + i);
}
