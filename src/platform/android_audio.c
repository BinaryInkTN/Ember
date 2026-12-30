#include "android_audio.h"
#include <stdio.h>

#ifdef __ANDROID__

#include <aroma_android.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>

#include "widgets/aroma_audio_out.h"

#define REC_BUF_COUNT 4
#define REC_RING_BUFFERS 64

struct AndroidRecorder {
    SLObjectItf engine_obj;
    SLEngineItf engine;
    SLObjectItf rec_obj;
    SLRecordItf record;
    SLAndroidSimpleBufferQueueItf queue;

    int sample_rate;
    int buf_frames;
    uint8_t *bufs[REC_BUF_COUNT];
    int order[REC_BUF_COUNT];
    int order_head;
    int order_tail;
    int order_count;

    pthread_mutex_t lock;
    pthread_cond_t cond;
    int16_t *ring;
    size_t ring_cap;
    size_t ring_head;
    size_t ring_tail;
    size_t ring_used;
    bool closing;
};

static void recorder_ring_push(AndroidRecorder *r, const int16_t *src,
                               size_t frames)
{
    if (!r || !src || frames == 0)
        return;
    if (frames > r->ring_cap)
        frames = r->ring_cap;
    size_t space = r->ring_cap - r->ring_used;
    if (frames > space) {
        size_t drop = frames - space;
        r->ring_tail = (r->ring_tail + drop) % r->ring_cap;
        r->ring_used -= drop;
    }
    size_t first = r->ring_cap - r->ring_head;
    if (first > frames)
        first = frames;
    memcpy(r->ring + r->ring_head, src, first * sizeof(int16_t));
    if (first < frames)
        memcpy(r->ring, src + first, (frames - first) * sizeof(int16_t));
    r->ring_head = (r->ring_head + frames) % r->ring_cap;
    r->ring_used += frames;
}

static void recorder_callback(SLAndroidSimpleBufferQueueItf bq, void *ctx)
{
    AndroidRecorder *r = (AndroidRecorder *)ctx;
    if (!r || !bq)
        return;
    pthread_mutex_lock(&r->lock);
    if (r->closing || r->order_count <= 0) {
        pthread_mutex_unlock(&r->lock);
        return;
    }
    int idx = r->order[r->order_head];
    r->order_head = (r->order_head + 1) % REC_BUF_COUNT;
    r->order_count--;
    if (idx >= 0 && idx < REC_BUF_COUNT && r->bufs[idx])
        recorder_ring_push(r, (const int16_t *)r->bufs[idx],
                           (size_t)r->buf_frames);
    if (!r->closing) {
        SLresult res =
            (*bq)->Enqueue(bq, r->bufs[idx], (SLuint32)(r->buf_frames * 2));
        if (res == SL_RESULT_SUCCESS) {
            r->order[r->order_tail] = idx;
            r->order_tail = (r->order_tail + 1) % REC_BUF_COUNT;
            r->order_count++;
        } else {
            r->closing = true;
        }
    }
    pthread_cond_broadcast(&r->cond);
    pthread_mutex_unlock(&r->lock);
}

static void recorder_teardown_sl(AndroidRecorder *r)
{
    if (!r)
        return;
    if (r->record)
        (*r->record)->SetRecordState(r->record, SL_RECORDSTATE_STOPPED);
    if (r->queue)
        (*r->queue)->Clear(r->queue);
    r->record = NULL;
    r->queue = NULL;
    if (r->rec_obj) {
        (*r->rec_obj)->Destroy(r->rec_obj);
        r->rec_obj = NULL;
    }
    r->engine = NULL;
    if (r->engine_obj) {
        (*r->engine_obj)->Destroy(r->engine_obj);
        r->engine_obj = NULL;
    }
}

static void deadline_after_ms(struct timespec *ts, int ms)
{
    clock_gettime(CLOCK_MONOTONIC, ts);
    if (ms < 0)
        ms = 0;
    ts->tv_sec += ms / 1000;
    ts->tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts->tv_nsec >= 1000000000L) {
        ts->tv_sec++;
        ts->tv_nsec -= 1000000000L;
    }
}

AndroidRecorder *android_recorder_open(int sample_rate_hz)
{
    if (sample_rate_hz < 8000 || sample_rate_hz > 48000)
        return NULL;
    if (!aroma_android_check_permission("android.permission.RECORD_AUDIO"))
        return NULL;

    AndroidRecorder *r = calloc(1, sizeof(*r));
    if (!r)
        return NULL;
    r->sample_rate = sample_rate_hz;
    r->buf_frames = sample_rate_hz / 50;
    if (r->buf_frames < 80)
        r->buf_frames = 80;
    r->ring_cap = (size_t)r->buf_frames * REC_RING_BUFFERS;
    r->ring = malloc(r->ring_cap * sizeof(int16_t));
    if (!r->ring)
        goto fail;

    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    if (pthread_mutex_init(&r->lock, NULL) != 0) {
        pthread_condattr_destroy(&attr);
        goto fail;
    }
    if (pthread_cond_init(&r->cond, &attr) != 0) {
        pthread_condattr_destroy(&attr);
        pthread_mutex_destroy(&r->lock);
        goto fail;
    }
    pthread_condattr_destroy(&attr);

    for (int i = 0; i < REC_BUF_COUNT; ++i) {
        r->bufs[i] = calloc(1, (size_t)r->buf_frames * 2);
        if (!r->bufs[i])
            goto fail_init;
        r->order[i] = i;
    }

    SLresult res =
        slCreateEngine(&r->engine_obj, 0, NULL, 0, NULL, NULL);
    if (res != SL_RESULT_SUCCESS || !r->engine_obj)
        goto fail_init;
    if ((*r->engine_obj)->Realize(r->engine_obj, SL_BOOLEAN_FALSE) !=
        SL_RESULT_SUCCESS)
        goto fail_init;
    if ((*r->engine_obj)->GetInterface(r->engine_obj, SL_IID_ENGINE,
                                       &r->engine) != SL_RESULT_SUCCESS ||
        !r->engine)
        goto fail_init;

    SLDataLocator_IODevice loc_dev = { SL_DATALOCATOR_IODEVICE,
                                       SL_IODEVICE_AUDIOINPUT,
                                       SL_DEFAULTDEVICEID_AUDIOINPUT, NULL };
    SLDataSource audio_src = { &loc_dev, NULL };
    SLDataLocator_AndroidSimpleBufferQueue loc_bq = {
        SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE, REC_BUF_COUNT
    };
    SLDataFormat_PCM fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.formatType = SL_DATAFORMAT_PCM;
    fmt.numChannels = 1;
    fmt.samplesPerSec = (SLuint32)sample_rate_hz * 1000u;
    fmt.bitsPerSample = SL_PCMSAMPLEFORMAT_FIXED_16;
    fmt.containerSize = SL_PCMSAMPLEFORMAT_FIXED_16;
    fmt.channelMask = SL_SPEAKER_FRONT_CENTER;
    fmt.endianness = SL_BYTEORDER_LITTLEENDIAN;
    SLDataSink audio_snk = { &loc_bq, &fmt };
    const SLInterfaceID ids[2] = { SL_IID_ANDROIDSIMPLEBUFFERQUEUE,
                                   SL_IID_ANDROIDCONFIGURATION };
    const SLboolean req[2] = { SL_BOOLEAN_TRUE, SL_BOOLEAN_FALSE };
    res = (*r->engine)->CreateAudioRecorder(
        r->engine, &r->rec_obj, &audio_src, &audio_snk, 2, ids, req);
    if (res != SL_RESULT_SUCCESS || !r->rec_obj)
        goto fail_init;

    SLAndroidConfigurationItf config;
    if ((*r->rec_obj)->GetInterface(r->rec_obj, SL_IID_ANDROIDCONFIGURATION,
                                    &config) == SL_RESULT_SUCCESS) {
        SLint32 preset = SL_ANDROID_RECORDING_PRESET_VOICE_COMMUNICATION;
        (*config)->SetConfiguration(config, SL_ANDROID_KEY_RECORDING_PRESET,
                                    &preset, sizeof(preset));
    }
    if ((*r->rec_obj)->Realize(r->rec_obj, SL_BOOLEAN_FALSE) !=
        SL_RESULT_SUCCESS)
        goto fail_init;
    if ((*r->rec_obj)->GetInterface(r->rec_obj, SL_IID_RECORD, &r->record) !=
            SL_RESULT_SUCCESS ||
        !r->record)
        goto fail_init;
    if ((*r->rec_obj)->GetInterface(
            r->rec_obj, SL_IID_ANDROIDSIMPLEBUFFERQUEUE, &r->queue) !=
            SL_RESULT_SUCCESS ||
        !r->queue)
        goto fail_init;
    if ((*r->queue)->RegisterCallback(r->queue, recorder_callback, r) !=
        SL_RESULT_SUCCESS)
        goto fail_init;

    r->order_head = 0;
    r->order_tail = 0;
    r->order_count = 0;
    for (int i = 0; i < REC_BUF_COUNT; ++i) {
        res = (*r->queue)->Enqueue(r->queue, r->bufs[i],
                                   (SLuint32)(r->buf_frames * 2));
        if (res != SL_RESULT_SUCCESS)
            goto fail_init;
        r->order[i] = i;
        r->order_tail = (r->order_tail + 1) % REC_BUF_COUNT;
        r->order_count++;
    }
    if ((*r->record)->SetRecordState(r->record, SL_RECORDSTATE_RECORDING) !=
        SL_RESULT_SUCCESS)
        goto fail_init;
    return r;

fail_init:
    recorder_teardown_sl(r);
    pthread_cond_destroy(&r->cond);
    pthread_mutex_destroy(&r->lock);
fail:
    for (int i = 0; i < REC_BUF_COUNT; ++i)
        free(r->bufs[i]);
    free(r->ring);
    free(r);
    return NULL;
}

void android_recorder_close(AndroidRecorder *r)
{
    if (!r)
        return;
    pthread_mutex_lock(&r->lock);
    r->closing = true;
    pthread_cond_broadcast(&r->cond);
    pthread_mutex_unlock(&r->lock);
    recorder_teardown_sl(r);
    for (int i = 0; i < REC_BUF_COUNT; ++i)
        free(r->bufs[i]);
    free(r->ring);
    pthread_cond_destroy(&r->cond);
    pthread_mutex_destroy(&r->lock);
    free(r);
}

size_t android_recorder_read(AndroidRecorder *r, int16_t *pcm, size_t frames,
                             int timeout_ms)
{
    if (!r || !pcm || frames == 0 || frames > r->ring_cap)
        return 0;
    pthread_mutex_lock(&r->lock);
    if (timeout_ms < 0) {
        while (!r->closing && r->ring_used < frames)
            pthread_cond_wait(&r->cond, &r->lock);
    } else if (timeout_ms > 0) {
        struct timespec deadline;
        deadline_after_ms(&deadline, timeout_ms);
        while (!r->closing && r->ring_used < frames) {
            int rc = pthread_cond_timedwait(&r->cond, &r->lock, &deadline);
            if (rc != 0)
                break;
        }
    }
    if (r->closing || r->ring_used < frames) {
        pthread_mutex_unlock(&r->lock);
        return 0;
    }
    size_t first = r->ring_cap - r->ring_tail;
    if (first > frames)
        first = frames;
    memcpy(pcm, r->ring + r->ring_tail, first * sizeof(int16_t));
    if (first < frames)
        memcpy(pcm + first, r->ring,
               (frames - first) * sizeof(int16_t));
    r->ring_tail = (r->ring_tail + frames) % r->ring_cap;
    r->ring_used -= frames;
    pthread_mutex_unlock(&r->lock);
    return frames;
}


static pthread_mutex_t g_out_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_out_refs;
static int g_out_rate;
static int g_out_channels;
static bool g_out_earpiece;

#define VOICE_OUT_BUFS 6
#define VOICE_OUT_FRAMES 480
#define VOICE_RING_FRAMES (VOICE_OUT_FRAMES * 64)

static SLObjectItf g_v_engine_obj;
static SLObjectItf g_v_mix_obj;
static SLObjectItf g_v_player_obj;
static SLPlayItf g_v_play;
static SLAndroidSimpleBufferQueueItf g_v_queue;
static int16_t g_v_bufs[VOICE_OUT_BUFS][VOICE_OUT_FRAMES * 2];
static int16_t *g_v_ring;
static size_t g_v_ring_cap;
static size_t g_v_ring_head;
static size_t g_v_ring_tail;
static size_t g_v_ring_used;
static int g_v_order[VOICE_OUT_BUFS];
static int g_v_order_head;
static int g_v_order_tail;
static int g_v_order_count;
static int g_v_ch;
static bool g_v_open;
static bool g_v_closing;

static void voice_ring_push_locked(const int16_t *src, size_t frames)
{
    if (!g_v_ring || !src || frames == 0 || g_v_ch <= 0)
        return;
    size_t ch = (size_t)g_v_ch;
    if (frames > g_v_ring_cap) {
        src += (frames - g_v_ring_cap) * ch;
        frames = g_v_ring_cap;
    }
    size_t space = g_v_ring_cap - g_v_ring_used;
    if (frames > space) {
        size_t drop = frames - space;
        g_v_ring_tail = (g_v_ring_tail + drop) % g_v_ring_cap;
        g_v_ring_used -= drop;
    }
    size_t first = g_v_ring_cap - g_v_ring_head;
    if (first > frames)
        first = frames;
    memcpy(g_v_ring + g_v_ring_head * ch, src, first * ch * sizeof(int16_t));
    if (first < frames)
        memcpy(g_v_ring, src + first * ch,
               (frames - first) * ch * sizeof(int16_t));
    g_v_ring_head = (g_v_ring_head + frames) % g_v_ring_cap;
    g_v_ring_used += frames;
}

static void voice_ring_pull_locked(int16_t *dst, size_t frames)
{
    size_t ch = g_v_ch > 0 ? (size_t)g_v_ch : 1;
    size_t take = frames < g_v_ring_used ? frames : g_v_ring_used;
    if (take > 0 && g_v_ring) {
        size_t first = g_v_ring_cap - g_v_ring_tail;
        if (first > take)
            first = take;
        memcpy(dst, g_v_ring + g_v_ring_tail * ch,
               first * ch * sizeof(int16_t));
        if (first < take)
            memcpy(dst + first * ch, g_v_ring,
                   (take - first) * ch * sizeof(int16_t));
        g_v_ring_tail = (g_v_ring_tail + take) % g_v_ring_cap;
        g_v_ring_used -= take;
    }
    if (take < frames)
        memset(dst + take * ch, 0, (frames - take) * ch * sizeof(int16_t));
}

static void voice_out_callback(SLAndroidSimpleBufferQueueItf bq, void *ctx)
{
    (void)ctx;
    pthread_mutex_lock(&g_out_lock);
    if (g_v_closing || !g_v_open || !bq || g_v_order_count <= 0) {
        pthread_mutex_unlock(&g_out_lock);
        return;
    }
    int idx = g_v_order[g_v_order_head];
    g_v_order_head = (g_v_order_head + 1) % VOICE_OUT_BUFS;
    g_v_order_count--;
    size_t ch = g_v_ch > 0 ? (size_t)g_v_ch : 1;
    voice_ring_pull_locked(g_v_bufs[idx], VOICE_OUT_FRAMES);
    SLresult res = (*bq)->Enqueue(
        bq, g_v_bufs[idx],
        (SLuint32)(VOICE_OUT_FRAMES * ch * sizeof(int16_t)));
    if (res == SL_RESULT_SUCCESS) {
        g_v_order[g_v_order_tail] = idx;
        g_v_order_tail = (g_v_order_tail + 1) % VOICE_OUT_BUFS;
        g_v_order_count++;
    }
    pthread_mutex_unlock(&g_out_lock);
}

static void jni_call_audio_route(bool has_arg, bool earpiece)
{
    JavaVM *vm = aroma_android_get_jvm();
    jobject activity = aroma_android_get_activity();
    if (!vm || !activity)
        return;
    JNIEnv *env = NULL;
    int detached = 0;
    jint st = (*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6);
    if (st == JNI_EDETACHED) {
        if ((*vm)->AttachCurrentThread(vm, &env, NULL) != JNI_OK || !env)
            return;
        detached = 1;
    } else if (st != JNI_OK || !env) {
        return;
    }

    jclass act_cls = (*env)->GetObjectClass(env, activity);
    if (act_cls) {
        jmethodID get_cl = (*env)->GetMethodID(env, act_cls, "getClassLoader",
                                               "()Ljava/lang/ClassLoader;");
        if (get_cl) {
            jobject cl = (*env)->CallObjectMethod(env, activity, get_cl);
            if (cl) {
                jclass cl_cls = (*env)->GetObjectClass(env, cl);
                jmethodID load_cls = (*env)->GetMethodID(
                    env, cl_cls, "loadClass",
                    "(Ljava/lang/String;)Ljava/lang/Class;");
                if (load_cls) {
                    jstring name = (*env)->NewStringUTF(
                        env, "com.binaryinktn.ember.AromaHelper");
                    jclass helper = (jclass)(*env)->CallObjectMethod(
                        env, cl, load_cls, name);
                    if ((*env)->ExceptionCheck(env)) {
                        (*env)->ExceptionClear(env);
                        helper = NULL;
                    }
                    if (helper) {
                        if (has_arg) {
                            jmethodID mid = (*env)->GetStaticMethodID(
                                env, helper, "setAudioRouteEarpiece", "(Z)V");
                            if (mid)
                                (*env)->CallStaticVoidMethod(
                                    env, helper, mid,
                                    earpiece ? JNI_TRUE : JNI_FALSE);
                        } else {
                            jmethodID mid = (*env)->GetStaticMethodID(
                                env, helper, "clearAudioRoute", "()V");
                            if (mid)
                                (*env)->CallStaticVoidMethod(env, helper, mid);
                        }
                        if ((*env)->ExceptionCheck(env))
                            (*env)->ExceptionClear(env);
                        (*env)->DeleteLocalRef(env, helper);
                    }
                    (*env)->DeleteLocalRef(env, name);
                }
                (*env)->DeleteLocalRef(env, cl_cls);
                (*env)->DeleteLocalRef(env, cl);
            }
        }
        (*env)->DeleteLocalRef(env, act_cls);
    }

    if (detached)
        (*vm)->DetachCurrentThread(vm);
}

static void voice_out_teardown_locked(void)
{
    g_v_closing = true;
    g_v_open = false;
    if (g_v_play)
        (*g_v_play)->SetPlayState(g_v_play, SL_PLAYSTATE_STOPPED);
    if (g_v_queue)
        (*g_v_queue)->Clear(g_v_queue);
    if (g_v_player_obj) {
        (*g_v_player_obj)->Destroy(g_v_player_obj);
        g_v_player_obj = NULL;
        g_v_play = NULL;
        g_v_queue = NULL;
    }
    if (g_v_mix_obj) {
        (*g_v_mix_obj)->Destroy(g_v_mix_obj);
        g_v_mix_obj = NULL;
    }
    if (g_v_engine_obj) {
        (*g_v_engine_obj)->Destroy(g_v_engine_obj);
        g_v_engine_obj = NULL;
    }
    free(g_v_ring);
    g_v_ring = NULL;
    g_v_ring_cap = 0;
    g_v_ring_head = 0;
    g_v_ring_tail = 0;
    g_v_ring_used = 0;
    g_v_order_head = 0;
    g_v_order_tail = 0;
    g_v_order_count = 0;
    g_v_ch = 0;
    g_v_closing = false;
}

static bool voice_out_open_locked(int sample_rate_hz, int channels)
{
    voice_out_teardown_locked();
    if (sample_rate_hz <= 0 || (channels != 1 && channels != 2))
        return false;
    if (slCreateEngine(&g_v_engine_obj, 0, NULL, 0, NULL, NULL) !=
            SL_RESULT_SUCCESS ||
        !g_v_engine_obj)
        goto fail;
    if ((*g_v_engine_obj)->Realize(g_v_engine_obj, SL_BOOLEAN_FALSE) !=
        SL_RESULT_SUCCESS)
        goto fail;
    SLEngineItf engine = NULL;
    if ((*g_v_engine_obj)->GetInterface(g_v_engine_obj, SL_IID_ENGINE,
                                        &engine) != SL_RESULT_SUCCESS ||
        !engine)
        goto fail;
    if ((*engine)->CreateOutputMix(engine, &g_v_mix_obj, 0, NULL, NULL) !=
            SL_RESULT_SUCCESS ||
        !g_v_mix_obj)
        goto fail;
    if ((*g_v_mix_obj)->Realize(g_v_mix_obj, SL_BOOLEAN_FALSE) !=
        SL_RESULT_SUCCESS)
        goto fail;

    SLDataLocator_AndroidSimpleBufferQueue loc_buf = {
        SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE, VOICE_OUT_BUFS};
    SLDataFormat_PCM fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.formatType = SL_DATAFORMAT_PCM;
    fmt.numChannels = (SLuint32)channels;
    fmt.samplesPerSec = (SLuint32)sample_rate_hz * 1000u;
    fmt.bitsPerSample = SL_PCMSAMPLEFORMAT_FIXED_16;
    fmt.containerSize = SL_PCMSAMPLEFORMAT_FIXED_16;
    fmt.channelMask = (channels == 2)
                          ? (SL_SPEAKER_FRONT_LEFT | SL_SPEAKER_FRONT_RIGHT)
                          : SL_SPEAKER_FRONT_CENTER;
    fmt.endianness = SL_BYTEORDER_LITTLEENDIAN;

    SLDataSource src = {&loc_buf, &fmt};
    SLDataLocator_OutputMix loc_mix = {SL_DATALOCATOR_OUTPUTMIX, g_v_mix_obj};
    SLDataSink sink = {&loc_mix, NULL};
    const SLInterfaceID ids[2] = {SL_IID_BUFFERQUEUE,
                                  SL_IID_ANDROIDCONFIGURATION};
    const SLboolean req[2] = {SL_BOOLEAN_TRUE, SL_BOOLEAN_TRUE};
    if ((*engine)->CreateAudioPlayer(engine, &g_v_player_obj, &src, &sink, 2,
                                     ids, req) != SL_RESULT_SUCCESS ||
        !g_v_player_obj)
        goto fail;

    SLAndroidConfigurationItf cfg = NULL;
    if ((*g_v_player_obj)
            ->GetInterface(g_v_player_obj, SL_IID_ANDROIDCONFIGURATION,
                           &cfg) == SL_RESULT_SUCCESS &&
        cfg) {
        SLint32 stream_type = SL_ANDROID_STREAM_VOICE;
        (*cfg)->SetConfiguration(cfg, SL_ANDROID_KEY_STREAM_TYPE, &stream_type,
                                 sizeof(stream_type));
    }

    if ((*g_v_player_obj)->Realize(g_v_player_obj, SL_BOOLEAN_FALSE) !=
        SL_RESULT_SUCCESS)
        goto fail;
    if ((*g_v_player_obj)->GetInterface(g_v_player_obj, SL_IID_PLAY,
                                        &g_v_play) != SL_RESULT_SUCCESS ||
        !g_v_play)
        goto fail;
    if ((*g_v_player_obj)->GetInterface(g_v_player_obj, SL_IID_BUFFERQUEUE,
                                        &g_v_queue) != SL_RESULT_SUCCESS ||
        !g_v_queue)
        goto fail;
    if ((*g_v_queue)->RegisterCallback(g_v_queue, voice_out_callback, NULL) !=
        SL_RESULT_SUCCESS)
        goto fail;

    g_v_ring_cap = VOICE_RING_FRAMES;
    g_v_ring = calloc(g_v_ring_cap * (size_t)channels, sizeof(int16_t));
    if (!g_v_ring)
        goto fail;
    g_v_ring_head = 0;
    g_v_ring_tail = 0;
    g_v_ring_used = 0;
    g_v_ch = channels;
    g_v_closing = false;
    g_v_open = true;
    g_v_order_head = 0;
    g_v_order_tail = 0;
    g_v_order_count = 0;

    for (int i = 0; i < VOICE_OUT_BUFS; ++i) {
        memset(g_v_bufs[i], 0,
               VOICE_OUT_FRAMES * (size_t)channels * sizeof(int16_t));
        if ((*g_v_queue)->Enqueue(
                g_v_queue, g_v_bufs[i],
                (SLuint32)(VOICE_OUT_FRAMES * (size_t)channels *
                           sizeof(int16_t))) != SL_RESULT_SUCCESS)
            goto fail;
        g_v_order[i] = i;
        g_v_order_tail = (g_v_order_tail + 1) % VOICE_OUT_BUFS;
        g_v_order_count++;
    }
    if ((*g_v_play)->SetPlayState(g_v_play, SL_PLAYSTATE_PLAYING) !=
        SL_RESULT_SUCCESS)
        goto fail;
    return true;

fail:
    voice_out_teardown_locked();
    return false;
}

bool android_audio_output_open(int sample_rate_hz, int channels)
{
    pthread_mutex_lock(&g_out_lock);
    if (g_out_refs > 0 && g_out_rate == sample_rate_hz &&
        g_out_channels == channels) {
        g_out_refs++;
        pthread_mutex_unlock(&g_out_lock);
        return true;
    }
    bool ok = false;
    if (g_out_earpiece) {
        ok = voice_out_open_locked(sample_rate_hz, channels);
        if (ok)
            jni_call_audio_route(true, true);
    } else {
        ok = aroma_audio_out_open(sample_rate_hz, channels);
    }
    if (!ok) {
        pthread_mutex_unlock(&g_out_lock);
        return false;
    }
    g_out_refs = 1;
    g_out_rate = sample_rate_hz;
    g_out_channels = channels;
    pthread_mutex_unlock(&g_out_lock);
    return true;
}

void android_audio_output_close(void)
{
    pthread_mutex_lock(&g_out_lock);
    if (g_out_refs <= 0) {
        pthread_mutex_unlock(&g_out_lock);
        return;
    }
    if (--g_out_refs == 0) {
        bool was_voice = g_v_open;
        g_out_rate = 0;
        g_out_channels = 0;
        if (was_voice)
            voice_out_teardown_locked();
        else
            aroma_audio_out_close();
    }
    pthread_mutex_unlock(&g_out_lock);
}

void android_audio_output_write(const int16_t *pcm, size_t frames)
{
    if (!pcm || frames == 0)
        return;
    pthread_mutex_lock(&g_out_lock);
    if (g_v_open && g_v_ring) {
        voice_ring_push_locked(pcm, frames);
        pthread_mutex_unlock(&g_out_lock);
        return;
    }
    pthread_mutex_unlock(&g_out_lock);
    aroma_audio_out_write(pcm, frames);
}

void android_audio_output_flush(void)
{
    pthread_mutex_lock(&g_out_lock);
    if (g_v_open) {
        g_v_ring_head = 0;
        g_v_ring_tail = 0;
        g_v_ring_used = 0;
        pthread_mutex_unlock(&g_out_lock);
        return;
    }
    pthread_mutex_unlock(&g_out_lock);
    aroma_audio_out_flush();
}

void android_audio_set_earpiece(bool enabled)
{
    pthread_mutex_lock(&g_out_lock);
    if (g_out_earpiece == enabled) {
        pthread_mutex_unlock(&g_out_lock);
        return;
    }
    g_out_earpiece = enabled;
    if (g_out_refs > 0 && g_out_rate > 0 && g_out_channels > 0) {
        int rate = g_out_rate;
        int ch = g_out_channels;
        if (enabled) {
            aroma_audio_out_close();
            (void)voice_out_open_locked(rate, ch);
        } else {
            voice_out_teardown_locked();
            (void)aroma_audio_out_open(rate, ch);
        }
    }
    pthread_mutex_unlock(&g_out_lock);
    jni_call_audio_route(true, enabled);
}

bool android_audio_is_earpiece(void)
{
    pthread_mutex_lock(&g_out_lock);
    bool val = g_out_earpiece;
    pthread_mutex_unlock(&g_out_lock);
    return val;
}

void android_audio_clear_route(void)
{
    pthread_mutex_lock(&g_out_lock);
    g_out_earpiece = false;
    pthread_mutex_unlock(&g_out_lock);
    jni_call_audio_route(false, false);
}

void android_clear_sensitive_cache(void)
{
    JavaVM *vm = aroma_android_get_jvm();
    jobject activity = aroma_android_get_activity();
    if (!vm || !activity)
        return;
    JNIEnv *env = NULL;
    int detached = 0;
    jint st = (*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6);
    if (st == JNI_EDETACHED) {
        if ((*vm)->AttachCurrentThread(vm, &env, NULL) != JNI_OK || !env)
            return;
        detached = 1;
    } else if (st != JNI_OK || !env) {
        return;
    }

    jclass act_cls = (*env)->GetObjectClass(env, activity);
    if (act_cls) {
        jmethodID get_cl = (*env)->GetMethodID(env, act_cls, "getClassLoader",
                                               "()Ljava/lang/ClassLoader;");
        if (get_cl) {
            jobject cl = (*env)->CallObjectMethod(env, activity, get_cl);
            jclass cl_cls = cl ? (*env)->GetObjectClass(env, cl) : NULL;
            jmethodID load_cls = cl_cls ? (*env)->GetMethodID(
                env, cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;") : NULL;
            if (load_cls) {
                jstring name = (*env)->NewStringUTF(
                    env, "com.binaryinktn.ember.AromaHelper");
                jclass helper = (jclass)(*env)->CallObjectMethod(
                    env, cl, load_cls, name);
                if ((*env)->ExceptionCheck(env)) {
                    (*env)->ExceptionClear(env);
                    helper = NULL;
                }
                if (helper) {
                    jmethodID mid = (*env)->GetStaticMethodID(
                        env, helper, "clearSensitiveCache", "()V");
                    if (mid)
                        (*env)->CallStaticVoidMethod(env, helper, mid);
                    if ((*env)->ExceptionCheck(env))
                        (*env)->ExceptionClear(env);
                    (*env)->DeleteLocalRef(env, helper);
                }
                if (name)
                    (*env)->DeleteLocalRef(env, name);
            }
            if (cl_cls)
                (*env)->DeleteLocalRef(env, cl_cls);
            if (cl)
                (*env)->DeleteLocalRef(env, cl);
        }
        (*env)->DeleteLocalRef(env, act_cls);
    }

    if (detached)
        (*vm)->DetachCurrentThread(vm);
}

static int android_call_helper_int(const char *method)
{
    JavaVM *vm = aroma_android_get_jvm();
    jobject activity = aroma_android_get_activity();
    if (!vm || !activity)
        return 0;
    JNIEnv *env = NULL;
    int detached = 0;
    jint st = (*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6);
    if (st == JNI_EDETACHED) {
        if ((*vm)->AttachCurrentThread(vm, &env, NULL) != JNI_OK || !env)
            return 0;
        detached = 1;
    } else if (st != JNI_OK || !env) {
        return 0;
    }

    int value = 0;
    jclass act_cls = (*env)->GetObjectClass(env, activity);
    if (act_cls) {
        jmethodID get_cl = (*env)->GetMethodID(env, act_cls, "getClassLoader",
                                               "()Ljava/lang/ClassLoader;");
        if (get_cl) {
            jobject cl = (*env)->CallObjectMethod(env, activity, get_cl);
            if (cl) {
                jclass cl_cls = (*env)->GetObjectClass(env, cl);
                jmethodID load_cls = (*env)->GetMethodID(
                    env, cl_cls, "loadClass",
                    "(Ljava/lang/String;)Ljava/lang/Class;");
                if (load_cls) {
                    jstring name = (*env)->NewStringUTF(
                        env, "com.binaryinktn.ember.AromaHelper");
                    jclass helper = (jclass)(*env)->CallObjectMethod(
                        env, cl, load_cls, name);
                    if ((*env)->ExceptionCheck(env)) {
                        (*env)->ExceptionClear(env);
                        helper = NULL;
                    }
                    if (helper) {
                        jmethodID mid = (*env)->GetStaticMethodID(
                            env, helper, method, "()I");
                        if ((*env)->ExceptionCheck(env)) {
                            (*env)->ExceptionClear(env);
                            mid = NULL;
                        }
                        if (mid)
                            value = (int)(*env)->CallStaticIntMethod(
                                env, helper, mid);
                        if ((*env)->ExceptionCheck(env)) {
                            (*env)->ExceptionClear(env);
                            value = 0;
                        }
                        (*env)->DeleteLocalRef(env, helper);
                    }
                    if (name)
                        (*env)->DeleteLocalRef(env, name);
                }
                if (cl_cls)
                    (*env)->DeleteLocalRef(env, cl_cls);
                (*env)->DeleteLocalRef(env, cl);
            }
        }
        (*env)->DeleteLocalRef(env, act_cls);
    }

    if (detached)
        (*vm)->DetachCurrentThread(vm);
    return value;
}

static int android_helper_dp(const char *method, int max_dp)
{
    int px = android_call_helper_int(method);
    if (px <= 0)
        return 0;
    int dp_val = aroma_android_px_to_dp(px);
    if (dp_val < 0)
        dp_val = 0;
    if (dp_val > max_dp)
        dp_val = max_dp;
    return dp_val;
}

int android_nav_bottom_inset_dp(void)
{
    return android_helper_dp("getNavBarBottomInsetPx", 80);
}

int android_top_inset_dp(void)
{
    return android_helper_dp("getStatusBarTopInsetPx", 100);
}

int android_window_width_dp(void)
{
    int value = android_call_helper_int("getWindowWidthDp");
    if (value < 0)
        value = 0;
    if (value > 3840)
        value = 3840;
    return value;
}

int android_window_height_dp(void)
{
    int value = android_call_helper_int("getWindowHeightDp");
    if (value < 0)
        value = 0;
    if (value > 3840)
        value = 3840;
    return value;
}

void android_optimize_image(const char *src_path, char *out_path, size_t out_size)
{
    if (!out_path || out_size == 0)
        return;
    out_path[0] = '\0';
    if (!src_path || !src_path[0])
        return;
    snprintf(out_path, out_size, "%s", src_path);

    JavaVM *vm = aroma_android_get_jvm();
    jobject activity = aroma_android_get_activity();
    if (!vm || !activity)
        return;
    JNIEnv *env = NULL;
    int detached = 0;
    jint st = (*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6);
    if (st == JNI_EDETACHED) {
        if ((*vm)->AttachCurrentThread(vm, &env, NULL) != JNI_OK || !env)
            return;
        detached = 1;
    } else if (st != JNI_OK || !env) {
        return;
    }

    jclass act_cls = (*env)->GetObjectClass(env, activity);
    if (act_cls) {
        jmethodID get_cl = (*env)->GetMethodID(env, act_cls, "getClassLoader",
                                               "()Ljava/lang/ClassLoader;");
        if (get_cl) {
            jobject cl = (*env)->CallObjectMethod(env, activity, get_cl);
            if (cl) {
                jclass cl_cls = (*env)->GetObjectClass(env, cl);
                jmethodID load_cls = (*env)->GetMethodID(
                    env, cl_cls, "loadClass",
                    "(Ljava/lang/String;)Ljava/lang/Class;");
                if (load_cls) {
                    jstring name = (*env)->NewStringUTF(
                        env, "com.binaryinktn.ember.AromaHelper");
                    jclass helper = (jclass)(*env)->CallObjectMethod(
                        env, cl, load_cls, name);
                    if ((*env)->ExceptionCheck(env)) {
                        (*env)->ExceptionClear(env);
                        helper = NULL;
                    }
                    if (helper) {
                        jmethodID mid = (*env)->GetStaticMethodID(
                            env, helper, "optimizeImageForChat",
                            "(Ljava/lang/String;)Ljava/lang/String;");
                        if (mid) {
                            jstring jsrc = (*env)->NewStringUTF(env, src_path);
                            jstring jres = (jstring)(*env)->CallStaticObjectMethod(
                                env, helper, mid, jsrc);
                            if (jres) {
                                const char *utf = (*env)->GetStringUTFChars(env, jres, NULL);
                                if (utf && utf[0])
                                    snprintf(out_path, out_size, "%s", utf);
                                if (utf)
                                    (*env)->ReleaseStringUTFChars(env, jres, utf);
                                (*env)->DeleteLocalRef(env, jres);
                            }
                            if (jsrc)
                                (*env)->DeleteLocalRef(env, jsrc);
                        }
                        if ((*env)->ExceptionCheck(env))
                            (*env)->ExceptionClear(env);
                        (*env)->DeleteLocalRef(env, helper);
                    }
                    (*env)->DeleteLocalRef(env, name);
                }
                (*env)->DeleteLocalRef(env, cl_cls);
                (*env)->DeleteLocalRef(env, cl);
            }
        }
        (*env)->DeleteLocalRef(env, act_cls);
    }

    if (detached)
        (*vm)->DetachCurrentThread(vm);
}

#else


bool android_audio_output_open(int sample_rate_hz, int channels)
{
    (void)sample_rate_hz;
    (void)channels;
    return false;
}
void android_audio_output_close(void) {}
void android_audio_output_write(const int16_t *pcm, size_t frames)
{
    (void)pcm;
    (void)frames;
}
void android_audio_output_flush(void) {}
void android_audio_set_earpiece(bool enabled) { (void)enabled; }
bool android_audio_is_earpiece(void) { return false; }
void android_audio_clear_route(void) {}
void android_clear_sensitive_cache(void) {}
int android_nav_bottom_inset_dp(void) { return 0; }
int android_top_inset_dp(void) { return 0; }
int android_window_width_dp(void) { return 0; }
int android_window_height_dp(void) { return 0; }
void android_optimize_image(const char *src_path, char *out_path, size_t out_size)
{
    if (!out_path || out_size == 0)
        return;
    snprintf(out_path, out_size, "%s", src_path ? src_path : "");
}

typedef struct AndroidRecorder AndroidRecorder;
AndroidRecorder *android_recorder_open(int sample_rate_hz)
{
    (void)sample_rate_hz;
    return NULL;
}
void android_recorder_close(AndroidRecorder *recorder) { (void)recorder; }
size_t android_recorder_read(AndroidRecorder *recorder, int16_t *pcm,
                             size_t frames, int timeout_ms)
{
    (void)recorder;
    (void)pcm;
    (void)frames;
    (void)timeout_ms;
    return 0;
}

#endif
