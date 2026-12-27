#include "audio_devices.h"
#include <stdio.h>
#include <string.h>

#if !defined(__ANDROID__) && !defined(__EMSCRIPTEN__) && !defined(_WIN32)
#include <pulse/pulseaudio.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>

#define MAX_AUDIO_DEVS 16

typedef struct {
    char name[256];
    char desc[128];
} AudioDev;

typedef struct {
    AudioDev inputs[MAX_AUDIO_DEVS];
    int input_count;
    AudioDev outputs[MAX_AUDIO_DEVS];
    int output_count;
    bool done;
    int pending;
} RefreshCtx;

static pthread_mutex_t g_dev_lock = PTHREAD_MUTEX_INITIALIZER;
static AudioDev g_inputs[MAX_AUDIO_DEVS];
static int g_input_count;
static int g_input_idx = -1;

static AudioDev g_outputs[MAX_AUDIO_DEVS];
static int g_output_count;
static int g_output_idx = -1;

static atomic_bool g_refreshing = false;

static void copy_str(char *dst, size_t sz, const char *src)
{
    if (!dst || sz == 0)
        return;
    snprintf(dst, sz, "%s", src ? src : "");
}

static void source_cb(pa_context *c, const pa_source_info *info, int eol, void *ud)
{
    (void)c;
    RefreshCtx *rc = (RefreshCtx *)ud;
    if (eol > 0 || !info) {
        if (--rc->pending <= 0)
            rc->done = true;
        return;
    }
    if (info->monitor_of_sink != PA_INVALID_INDEX)
        return;
    if (rc->input_count < MAX_AUDIO_DEVS) {
        copy_str(rc->inputs[rc->input_count].name, sizeof(rc->inputs[0].name), info->name);
        copy_str(rc->inputs[rc->input_count].desc, sizeof(rc->inputs[0].desc),
                 info->description && info->description[0] ? info->description : info->name);
        rc->input_count++;
    }
}

static void sink_cb(pa_context *c, const pa_sink_info *info, int eol, void *ud)
{
    (void)c;
    RefreshCtx *rc = (RefreshCtx *)ud;
    if (eol > 0 || !info) {
        if (--rc->pending <= 0)
            rc->done = true;
        return;
    }
    if (rc->output_count < MAX_AUDIO_DEVS) {
        copy_str(rc->outputs[rc->output_count].name, sizeof(rc->outputs[0].name), info->name);
        copy_str(rc->outputs[rc->output_count].desc, sizeof(rc->outputs[0].desc),
                 info->description && info->description[0] ? info->description : info->name);
        rc->output_count++;
    }
}

static void state_cb(pa_context *c, void *ud)
{
    RefreshCtx *rc = (RefreshCtx *)ud;
    pa_context_state_t st = pa_context_get_state(c);
    if (st == PA_CONTEXT_READY) {
        rc->pending = 2;
        pa_operation *op1 = pa_context_get_source_info_list(c, source_cb, rc);
        if (op1) pa_operation_unref(op1);
        else rc->pending--;
        pa_operation *op2 = pa_context_get_sink_info_list(c, sink_cb, rc);
        if (op2) pa_operation_unref(op2);
        else rc->pending--;
        if (rc->pending <= 0)
            rc->done = true;
    } else if (st == PA_CONTEXT_FAILED || st == PA_CONTEXT_TERMINATED) {
        rc->done = true;
    }
}

void audio_devices_refresh(void)
{
    RefreshCtx rc;
    memset(&rc, 0, sizeof(rc));

    pa_mainloop *ml = pa_mainloop_new();
    if (ml) {
        pa_mainloop_api *api = pa_mainloop_get_api(ml);
        pa_context *ctx = pa_context_new(api, "EmberAudioDevices");
        if (ctx) {
            pa_context_set_state_callback(ctx, state_cb, &rc);
            if (pa_context_connect(ctx, NULL, PA_CONTEXT_NOFLAGS, NULL) >= 0) {
                int iter = 0;
                while (!rc.done && iter++ < 400) {
                    int ret = 0;
                    if (pa_mainloop_iterate(ml, 0, &ret) < 0)
                        break;
                    if (iter % 10 == 0) {
                        struct timespec ts = {0, 2000000L};
                        nanosleep(&ts, NULL);
                    }
                }
            }
            pa_context_disconnect(ctx);
            pa_context_unref(ctx);
        }
        pa_mainloop_free(ml);
    }

    pthread_mutex_lock(&g_dev_lock);
    char prev_in[256] = "";
    char prev_out[256] = "";
    if (g_input_idx >= 0 && g_input_idx < g_input_count)
        copy_str(prev_in, sizeof(prev_in), g_inputs[g_input_idx].name);
    if (g_output_idx >= 0 && g_output_idx < g_output_count)
        copy_str(prev_out, sizeof(prev_out), g_outputs[g_output_idx].name);

    g_input_count = rc.input_count;
    memcpy(g_inputs, rc.inputs, sizeof(g_inputs));
    g_output_count = rc.output_count;
    memcpy(g_outputs, rc.outputs, sizeof(g_outputs));

    g_input_idx = -1;
    if (prev_in[0]) {
        for (int i = 0; i < g_input_count; ++i)
            if (strcmp(g_inputs[i].name, prev_in) == 0) {
                g_input_idx = i;
                break;
            }
    }
    g_output_idx = -1;
    if (prev_out[0]) {
        for (int i = 0; i < g_output_count; ++i)
            if (strcmp(g_outputs[i].name, prev_out) == 0) {
                g_output_idx = i;
                break;
            }
    }
    pthread_mutex_unlock(&g_dev_lock);
}

static void *refresh_worker(void *arg)
{
    (void)arg;
    audio_devices_refresh();
    atomic_store_explicit(&g_refreshing, false, memory_order_release);
    return NULL;
}

void audio_devices_refresh_async(void)
{
    bool expected = false;
    if (!atomic_compare_exchange_strong(&g_refreshing, &expected, true))
        return;
    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &attr, refresh_worker, NULL) != 0)
        atomic_store_explicit(&g_refreshing, false, memory_order_release);
    pthread_attr_destroy(&attr);
}

int audio_input_count(void)
{
    pthread_mutex_lock(&g_dev_lock);
    int c = g_input_count;
    pthread_mutex_unlock(&g_dev_lock);
    return c;
}

int audio_input_selected_index(void)
{
    pthread_mutex_lock(&g_dev_lock);
    int idx = (g_input_idx >= 0 && g_input_idx < g_input_count) ? g_input_idx : -1;
    pthread_mutex_unlock(&g_dev_lock);
    return idx;
}

const char *audio_input_desc_at(int index)
{
    pthread_mutex_lock(&g_dev_lock);
    const char *res = (index >= 0 && index < g_input_count)
                          ? g_inputs[index].desc
                          : "System default";
    pthread_mutex_unlock(&g_dev_lock);
    return res;
}

void audio_input_select(int index)
{
    pthread_mutex_lock(&g_dev_lock);
    if (index >= 0 && index < g_input_count)
        g_input_idx = index;
    else
        g_input_idx = -1;
    pthread_mutex_unlock(&g_dev_lock);
}

const char *audio_input_selected_name(void)
{
    pthread_mutex_lock(&g_dev_lock);
    const char *res = (g_input_idx >= 0 && g_input_idx < g_input_count)
                          ? g_inputs[g_input_idx].name
                          : NULL;
    pthread_mutex_unlock(&g_dev_lock);
    return res;
}

const char *audio_input_selected_desc(void)
{
    pthread_mutex_lock(&g_dev_lock);
    const char *res = (g_input_idx >= 0 && g_input_idx < g_input_count)
                          ? g_inputs[g_input_idx].desc
                          : "System default";
    pthread_mutex_unlock(&g_dev_lock);
    return res;
}

void audio_input_cycle(void)
{
    audio_devices_refresh();
    pthread_mutex_lock(&g_dev_lock);
    if (g_input_count == 0) {
        g_input_idx = -1;
    } else {
        g_input_idx++;
        if (g_input_idx >= g_input_count)
            g_input_idx = -1;
    }
    pthread_mutex_unlock(&g_dev_lock);
}

int audio_output_count(void)
{
    pthread_mutex_lock(&g_dev_lock);
    int c = g_output_count;
    pthread_mutex_unlock(&g_dev_lock);
    return c;
}

int audio_output_selected_index(void)
{
    pthread_mutex_lock(&g_dev_lock);
    int idx = (g_output_idx >= 0 && g_output_idx < g_output_count) ? g_output_idx : -1;
    pthread_mutex_unlock(&g_dev_lock);
    return idx;
}

const char *audio_output_desc_at(int index)
{
    pthread_mutex_lock(&g_dev_lock);
    const char *res = (index >= 0 && index < g_output_count)
                          ? g_outputs[index].desc
                          : "System default";
    pthread_mutex_unlock(&g_dev_lock);
    return res;
}

void audio_output_select(int index)
{
    pthread_mutex_lock(&g_dev_lock);
    if (index >= 0 && index < g_output_count)
        g_output_idx = index;
    else
        g_output_idx = -1;
    pthread_mutex_unlock(&g_dev_lock);
}

const char *audio_output_selected_name(void)
{
    pthread_mutex_lock(&g_dev_lock);
    const char *res = (g_output_idx >= 0 && g_output_idx < g_output_count)
                          ? g_outputs[g_output_idx].name
                          : NULL;
    pthread_mutex_unlock(&g_dev_lock);
    return res;
}

const char *audio_output_selected_desc(void)
{
    pthread_mutex_lock(&g_dev_lock);
    const char *res = (g_output_idx >= 0 && g_output_idx < g_output_count)
                          ? g_outputs[g_output_idx].desc
                          : "System default";
    pthread_mutex_unlock(&g_dev_lock);
    return res;
}

void audio_output_cycle(void)
{
    audio_devices_refresh();
    pthread_mutex_lock(&g_dev_lock);
    if (g_output_count == 0) {
        g_output_idx = -1;
    } else {
        g_output_idx++;
        if (g_output_idx >= g_output_count)
            g_output_idx = -1;
    }
    pthread_mutex_unlock(&g_dev_lock);
}

#elif defined(_WIN32)
#include <windows.h>
#include <mmsystem.h>
#include <pthread.h>

#define MAX_AUDIO_DEVS 16

typedef struct {
    char name[256];
    char desc[128];
} AudioDev;

static pthread_mutex_t g_dev_lock = PTHREAD_MUTEX_INITIALIZER;
static AudioDev g_inputs[MAX_AUDIO_DEVS];
static int g_input_count;
static int g_input_idx = -1;
static AudioDev g_outputs[MAX_AUDIO_DEVS];
static int g_output_count;
static int g_output_idx = -1;

static void copy_str(char *dst, size_t sz, const char *src)
{
    if (!dst || sz == 0)
        return;
    snprintf(dst, sz, "%s", src ? src : "");
}

static void refresh_devices_win(void)
{
    AudioDev new_inputs[MAX_AUDIO_DEVS];
    AudioDev new_outputs[MAX_AUDIO_DEVS];
    memset(new_inputs, 0, sizeof(new_inputs));
    memset(new_outputs, 0, sizeof(new_outputs));
    int in_count = 0, out_count = 0;

    UINT in_n = waveInGetNumDevs();
    for (UINT i = 0; i < in_n && in_count < MAX_AUDIO_DEVS; ++i) {
        WAVEINCAPSA caps;
        memset(&caps, 0, sizeof(caps));
        char generic[64];
        snprintf(generic, sizeof(generic), "Microphone %u", (unsigned)(i + 1));
        bool have = waveInGetDevCapsA((UINT_PTR)i, &caps, sizeof(caps)) ==
                    MMSYSERR_NOERROR;
        char desc[128];
        copy_str(desc, sizeof(desc),
                 have && caps.szPname[0] ? caps.szPname : generic);
        snprintf(new_inputs[in_count].name, sizeof(new_inputs[0].name),
                 "wavein:%u", (unsigned)i);
        copy_str(new_inputs[in_count].desc, sizeof(new_inputs[0].desc), desc);
        in_count++;
    }

    UINT out_n = waveOutGetNumDevs();
    for (UINT i = 0; i < out_n && out_count < MAX_AUDIO_DEVS; ++i) {
        WAVEOUTCAPSA caps;
        memset(&caps, 0, sizeof(caps));
        char generic[64];
        snprintf(generic, sizeof(generic), "Speakers %u", (unsigned)(i + 1));
        bool have = waveOutGetDevCapsA((UINT_PTR)i, &caps, sizeof(caps)) ==
                    MMSYSERR_NOERROR;
        char desc[128];
        copy_str(desc, sizeof(desc),
                 have && caps.szPname[0] ? caps.szPname : generic);
        snprintf(new_outputs[out_count].name, sizeof(new_outputs[0].name),
                 "waveout:%u", (unsigned)i);
        copy_str(new_outputs[out_count].desc, sizeof(new_outputs[0].desc), desc);
        out_count++;
    }

    pthread_mutex_lock(&g_dev_lock);
    char prev_in[256] = "";
    char prev_out[256] = "";
    if (g_input_idx >= 0 && g_input_idx < g_input_count)
        copy_str(prev_in, sizeof(prev_in), g_inputs[g_input_idx].name);
    if (g_output_idx >= 0 && g_output_idx < g_output_count)
        copy_str(prev_out, sizeof(prev_out), g_outputs[g_output_idx].name);

    g_input_count = in_count;
    memcpy(g_inputs, new_inputs, sizeof(g_inputs));
    g_output_count = out_count;
    memcpy(g_outputs, new_outputs, sizeof(g_outputs));

    g_input_idx = -1;
    if (prev_in[0]) {
        for (int i = 0; i < g_input_count; ++i)
            if (strcmp(g_inputs[i].name, prev_in) == 0) {
                g_input_idx = i;
                break;
            }
    }
    g_output_idx = -1;
    if (prev_out[0]) {
        for (int i = 0; i < g_output_count; ++i)
            if (strcmp(g_outputs[i].name, prev_out) == 0) {
                g_output_idx = i;
                break;
            }
    }
    pthread_mutex_unlock(&g_dev_lock);
}

void audio_devices_refresh(void) { refresh_devices_win(); }
void audio_devices_refresh_async(void) { refresh_devices_win(); }

int audio_input_count(void)
{
    pthread_mutex_lock(&g_dev_lock);
    int c = g_input_count;
    pthread_mutex_unlock(&g_dev_lock);
    return c;
}

int audio_input_selected_index(void)
{
    pthread_mutex_lock(&g_dev_lock);
    int idx = (g_input_idx >= 0 && g_input_idx < g_input_count) ? g_input_idx : -1;
    pthread_mutex_unlock(&g_dev_lock);
    return idx;
}

const char *audio_input_desc_at(int index)
{
    pthread_mutex_lock(&g_dev_lock);
    const char *res = (index >= 0 && index < g_input_count)
                          ? g_inputs[index].desc
                          : "System default";
    pthread_mutex_unlock(&g_dev_lock);
    return res;
}

void audio_input_select(int index)
{
    pthread_mutex_lock(&g_dev_lock);
    g_input_idx = (index >= 0 && index < g_input_count) ? index : -1;
    pthread_mutex_unlock(&g_dev_lock);
}

const char *audio_input_selected_name(void)
{
    pthread_mutex_lock(&g_dev_lock);
    const char *res = (g_input_idx >= 0 && g_input_idx < g_input_count)
                          ? g_inputs[g_input_idx].name
                          : NULL;
    pthread_mutex_unlock(&g_dev_lock);
    return res;
}

const char *audio_input_selected_desc(void)
{
    pthread_mutex_lock(&g_dev_lock);
    const char *res = (g_input_idx >= 0 && g_input_idx < g_input_count)
                          ? g_inputs[g_input_idx].desc
                          : "System default";
    pthread_mutex_unlock(&g_dev_lock);
    return res;
}

void audio_input_cycle(void)
{
    refresh_devices_win();
    pthread_mutex_lock(&g_dev_lock);
    if (g_input_count == 0) {
        g_input_idx = -1;
    } else {
        g_input_idx++;
        if (g_input_idx >= g_input_count)
            g_input_idx = -1;
    }
    pthread_mutex_unlock(&g_dev_lock);
}

int audio_output_count(void)
{
    pthread_mutex_lock(&g_dev_lock);
    int c = g_output_count;
    pthread_mutex_unlock(&g_dev_lock);
    return c;
}

int audio_output_selected_index(void)
{
    pthread_mutex_lock(&g_dev_lock);
    int idx = (g_output_idx >= 0 && g_output_idx < g_output_count) ? g_output_idx : -1;
    pthread_mutex_unlock(&g_dev_lock);
    return idx;
}

const char *audio_output_desc_at(int index)
{
    pthread_mutex_lock(&g_dev_lock);
    const char *res = (index >= 0 && index < g_output_count)
                          ? g_outputs[index].desc
                          : "System default";
    pthread_mutex_unlock(&g_dev_lock);
    return res;
}

void audio_output_select(int index)
{
    pthread_mutex_lock(&g_dev_lock);
    g_output_idx = (index >= 0 && index < g_output_count) ? index : -1;
    pthread_mutex_unlock(&g_dev_lock);
}

const char *audio_output_selected_name(void)
{
    pthread_mutex_lock(&g_dev_lock);
    const char *res = (g_output_idx >= 0 && g_output_idx < g_output_count)
                          ? g_outputs[g_output_idx].name
                          : NULL;
    pthread_mutex_unlock(&g_dev_lock);
    return res;
}

const char *audio_output_selected_desc(void)
{
    pthread_mutex_lock(&g_dev_lock);
    const char *res = (g_output_idx >= 0 && g_output_idx < g_output_count)
                          ? g_outputs[g_output_idx].desc
                          : "System default";
    pthread_mutex_unlock(&g_dev_lock);
    return res;
}

void audio_output_cycle(void)
{
    refresh_devices_win();
    pthread_mutex_lock(&g_dev_lock);
    if (g_output_count == 0) {
        g_output_idx = -1;
    } else {
        g_output_idx++;
        if (g_output_idx >= g_output_count)
            g_output_idx = -1;
    }
    pthread_mutex_unlock(&g_dev_lock);
}

#else

void audio_devices_refresh(void) {}
void audio_devices_refresh_async(void) {}
int audio_input_count(void) { return 0; }
int audio_input_selected_index(void) { return -1; }
const char *audio_input_desc_at(int index) { (void)index; return "System default"; }
const char *audio_input_selected_name(void) { return NULL; }
const char *audio_input_selected_desc(void) { return "System default"; }
void audio_input_select(int index) { (void)index; }
void audio_input_cycle(void) {}
int audio_output_count(void) { return 0; }
int audio_output_selected_index(void) { return -1; }
const char *audio_output_desc_at(int index) { (void)index; return "System default"; }
const char *audio_output_selected_name(void) { return NULL; }
const char *audio_output_selected_desc(void) { return "System default"; }
void audio_output_select(int index) { (void)index; }
void audio_output_cycle(void) {}

#endif
