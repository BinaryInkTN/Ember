#ifndef AROMA_WEBRTC_ENGINE_H
#define AROMA_WEBRTC_ENGINE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AROMA_RTC_MAX_PEERS 8
typedef struct AromaWebRtc AromaWebRtc;

enum { AROMA_RTC_EV_GATEWAY_READY = 1, AROMA_RTC_EV_MESSAGE_CREATE,
       AROMA_RTC_EV_MESSAGE_UPDATE, AROMA_RTC_EV_MESSAGE_DELETE,
       AROMA_RTC_EV_TYPING_START, AROMA_RTC_EV_PRESENCE_UPDATE,
       AROMA_RTC_EV_CHANNEL_UPDATE, AROMA_RTC_EV_VOICE_STATE_UPDATE,
       AROMA_RTC_EV_PEER_STATE, AROMA_RTC_EV_SIGNAL_RECEIVED };

typedef struct { int type, channel_id, guild_id, user_id; char text[256]; } AromaRtcEvent;
typedef struct { int user_id, conn_state; bool self_mute, has_video, video_enabled; } AromaRtcPeerStats;
typedef struct {
    bool gateway_connected;
    int connected_peers, peer_count;
    uint64_t audio_tx_packets, video_tx_packets, audio_rx_packets, video_rx_packets;
    AromaRtcPeerStats peers[AROMA_RTC_MAX_PEERS];
} AromaRtcStats;

AromaWebRtc *aroma_webrtc_create(const char *url, const char *token, int self_id);
void aroma_webrtc_destroy(AromaWebRtc *c);
void aroma_webrtc_set_auth(AromaWebRtc *c, const char *url, const char *token, int self_id);
bool aroma_webrtc_join_voice(AromaWebRtc *c, int channel, const char *participants,
                             const char *ice, unsigned long long last_signal);
void aroma_webrtc_leave_voice(AromaWebRtc *c);
void aroma_webrtc_sync_participants(AromaWebRtc *c, const char *json);
bool aroma_webrtc_get_stats(AromaWebRtc *c, AromaRtcStats *out);
bool aroma_webrtc_poll_event(AromaWebRtc *c, AromaRtcEvent *out);
bool aroma_webrtc_push_signal(AromaWebRtc *c, const char *json);
int aroma_webrtc_pop_outgoing_signal(AromaWebRtc *c, char *out, size_t max);
bool aroma_webrtc_push_audio_opus(AromaWebRtc *c, const uint8_t *d, size_t len, uint32_t ms);
int aroma_webrtc_pop_audio_opus(AromaWebRtc *c, int *user_id, uint8_t *out, size_t max);
bool aroma_webrtc_push_video_vp8(AromaWebRtc *c, const uint8_t *d, size_t len, uint32_t ms);
int aroma_webrtc_pop_video_vp8(AromaWebRtc *c, int *user_id, uint8_t *out, size_t max);


bool voice_take_frame(char *b64, size_t size);
void voice_receive_frame(int user_id, const char *b64);
#endif
