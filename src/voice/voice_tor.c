#define _DEFAULT_SOURCE
#include "webrtc_engine.h"
#include "cJSON.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define FRAME_MAX 120
#define QUEUE 100
#define PREBUFFER 15

typedef struct { uint8_t len, data[FRAME_MAX]; } Frame;
typedef struct { Frame f[QUEUE]; int head, count; } Ring;
typedef struct { int uid; bool mute, playing; int64_t due, seen; Ring q; } Peer;
struct AromaWebRtc { int self_id; };

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static bool joined;
static Ring tx;
static Peer peers[AROMA_RTC_MAX_PEERS];
static uint64_t tx_total, rx_total;
static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int64_t now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static void ring_push(Ring *r, const uint8_t *d, size_t n) {
    if (r->count == QUEUE) { r->head = (r->head + 1) % QUEUE; r->count--; }
    Frame *f = &r->f[(r->head + r->count++) % QUEUE];
    f->len = (uint8_t)n;
    memcpy(f->data, d, n);
}
static bool ring_pop(Ring *r, Frame *out) {
    if (!r->count) return false;
    *out = r->f[r->head];
    r->head = (r->head + 1) % QUEUE;
    r->count--;
    return true;
}
static void reset(bool join) {
    pthread_mutex_lock(&lock);
    joined = join;
    memset(&tx, 0, sizeof(tx));
    memset(peers, 0, sizeof(peers));
    tx_total = rx_total = 0;
    pthread_mutex_unlock(&lock);
}

AromaWebRtc *aroma_webrtc_create(const char *u, const char *t, int id) {
    (void)u; (void)t;
    AromaWebRtc *c = calloc(1, sizeof(*c));
    if (c) c->self_id = id;
    return c;
}
void aroma_webrtc_destroy(AromaWebRtc *c) { reset(false); free(c); }
void aroma_webrtc_set_auth(AromaWebRtc *c, const char *u, const char *t, int id) {
    (void)u; (void)t;
    if (c) c->self_id = id;
}
void aroma_webrtc_leave_voice(AromaWebRtc *c) { (void)c; reset(false); }

void aroma_webrtc_sync_participants(AromaWebRtc *c, const char *json) {
    cJSON *list = cJSON_Parse(json), *p;
    if (!list) return;
    pthread_mutex_lock(&lock);
    bool keep[AROMA_RTC_MAX_PEERS] = {false};
    cJSON_ArrayForEach(p, list) {
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(p, "userId");
        if (!cJSON_IsNumber(id) || id->valueint <= 0 ||
            (c && id->valueint == c->self_id)) continue;
        int slot = -1;
        for (int i = 0; i < AROMA_RTC_MAX_PEERS; ++i)
            if (peers[i].uid == id->valueint) { slot = i; break; }
            else if (slot < 0 && !peers[i].uid) slot = i;
        if (slot < 0) continue;
        peers[slot].uid = id->valueint;
        peers[slot].mute = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(p, "selfMute"));
        keep[slot] = true;
    }
    for (int i = 0; i < AROMA_RTC_MAX_PEERS; ++i)
        if (!keep[i]) memset(&peers[i], 0, sizeof(peers[i]));
    pthread_mutex_unlock(&lock);
    cJSON_Delete(list);
}
bool aroma_webrtc_join_voice(AromaWebRtc *c, int channel, const char *participants,
                             const char *ice, unsigned long long last_signal) {
    (void)channel; (void)ice; (void)last_signal;
    reset(true);
    aroma_webrtc_sync_participants(c, participants);
    return true;
}

bool aroma_webrtc_push_audio_opus(AromaWebRtc *c, const uint8_t *d, size_t len, uint32_t ms) {
    (void)c; (void)ms;
    if (!len || len > FRAME_MAX) return false;
    pthread_mutex_lock(&lock);
    bool ok = joined;
    if (ok) { ring_push(&tx, d, len); tx_total++; }
    pthread_mutex_unlock(&lock);
    return ok;
}

bool voice_take_frame(char *out, size_t size) {
    Frame f;
    pthread_mutex_lock(&lock);
    bool ok = size > 4 * ((FRAME_MAX + 2) / 3) && ring_pop(&tx, &f);
    pthread_mutex_unlock(&lock);
    if (!ok) return false;
    for (int i = 0; i < f.len; i += 3) {
        uint32_t v = (uint32_t)f.data[i] << 16;
        if (i + 1 < f.len) v |= (uint32_t)f.data[i + 1] << 8;
        if (i + 2 < f.len) v |= f.data[i + 2];
        *out++ = B64[v >> 18];
        *out++ = B64[(v >> 12) & 63];
        *out++ = i + 1 < f.len ? B64[(v >> 6) & 63] : '=';
        *out++ = i + 2 < f.len ? B64[v & 63] : '=';
    }
    *out = '\0';
    return true;
}

void voice_receive_frame(int uid, const char *s) {
    uint8_t d[FRAME_MAX];
    size_t n = 0;
    uint32_t v = 0;
    for (int bits = 0; *s && *s != '='; ++s) {
        const char *p = strchr(B64, *s);
        if (!p) return;
        v = (v << 6) | (uint32_t)(p - B64);
        if ((bits += 6) >= 8) {
            if (n == FRAME_MAX) return;
            d[n++] = (uint8_t)(v >> (bits -= 8));
        }
    }
    pthread_mutex_lock(&lock);
    for (int i = 0; n && i < AROMA_RTC_MAX_PEERS; ++i)
        if (uid > 0 && peers[i].uid == uid) {
            ring_push(&peers[i].q, d, n);
            peers[i].seen = now_ms();
            rx_total++;
        }
    pthread_mutex_unlock(&lock);
}


static int64_t next_tick(int64_t now) { return (now / 20 + 1) * 20; }


int aroma_webrtc_pop_audio_opus(AromaWebRtc *c, int *uid, uint8_t *out, size_t max) {
    (void)c;
    int len = 0;
    int64_t now = now_ms();
    pthread_mutex_lock(&lock);
    for (int i = 0; i < AROMA_RTC_MAX_PEERS && !len; ++i) {
        Peer *p = &peers[i];

        if (!p->playing && p->q.count &&
            (p->q.count >= PREBUFFER || now - p->seen >= 300)) {
            p->playing = true;
            p->due = now - now % 20;
        }
        if (!p->playing || now < p->due) continue;
        Frame f;
        while (p->q.count > 50) ring_pop(&p->q, &f);
        if (!ring_pop(&p->q, &f)) { p->playing = false; continue; }
        p->due += 20;

        if (p->due <= now) p->due = next_tick(now);
        if (f.len <= max) { memcpy(out, f.data, f.len); len = f.len; *uid = p->uid; }
    }
    pthread_mutex_unlock(&lock);
    return len;
}

bool aroma_webrtc_get_stats(AromaWebRtc *c, AromaRtcStats *s) {
    (void)c;
    memset(s, 0, sizeof(*s));
    pthread_mutex_lock(&lock);
    for (int i = 0; i < AROMA_RTC_MAX_PEERS; ++i) {
        if (!peers[i].uid) continue;
        AromaRtcPeerStats *o = &s->peers[s->peer_count++];
        o->user_id = peers[i].uid;
        o->self_mute = peers[i].mute;
        o->conn_state = peers[i].seen && now_ms() - peers[i].seen < 3000;
        s->connected_peers += o->conn_state;
    }
    s->audio_tx_packets = tx_total;
    s->audio_rx_packets = rx_total;
    pthread_mutex_unlock(&lock);
    return true;
}


bool aroma_webrtc_poll_event(AromaWebRtc *c, AromaRtcEvent *e) { (void)c; (void)e; return false; }
bool aroma_webrtc_push_signal(AromaWebRtc *c, const char *j) { (void)c; (void)j; return false; }
int aroma_webrtc_pop_outgoing_signal(AromaWebRtc *c, char *o, size_t m) { (void)c; (void)o; (void)m; return 0; }
bool aroma_webrtc_push_video_vp8(AromaWebRtc *c, const uint8_t *d, size_t n, uint32_t ms) {
    (void)c; (void)d; (void)n; (void)ms; return false;
}
int aroma_webrtc_pop_video_vp8(AromaWebRtc *c, int *u, uint8_t *o, size_t m) {
    (void)c; (void)u; (void)o; (void)m; return 0;
}
