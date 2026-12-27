#ifndef AROMA_COMMUNITY_CHAT_P2P_H
#define AROMA_COMMUNITY_CHAT_P2P_H

#include "cJSON.h"

#include <stdbool.h>
#include <stddef.h>


typedef struct P2PClient {
    char base_url[256];
    char token[256];
    char error[256];
    bool ready;
} P2PClient;

#define P2P_EVENT_MESSAGES 0x01
#define P2P_EVENT_CHANNELS 0x02
#define P2P_EVENT_PRESENCE 0x04
#define P2P_EVENT_VOICE 0x08
#define P2P_EVENT_FRIENDS 0x10
#define P2P_EVENT_TYPING 0x20
#define P2P_EVENT_CALL 0x40
#define P2P_EVENT_MENTION 0x80
#define P2P_EVENT_DECLINED 0x100

typedef void (*P2PBusyHook)(bool busy);

bool p2p_connect(P2PClient *client);
cJSON *p2p_request(P2PClient *client, const char *method, const char *path,
                   const cJSON *body);
cJSON *p2p_upload_file(P2PClient *client, const char *file_path);
const char *p2p_error(const P2PClient *client);
void p2p_set_busy_hook(P2PBusyHook hook);


int p2p_poll(P2PClient *client);


void p2p_pump_voice(P2PClient *client, void *rtc);


bool p2p_take_typing(int *channel_id, char *name, size_t name_size);


bool p2p_take_call(char *name, size_t name_size);


int p2p_call_channel(void);


bool p2p_take_friend_request(int *request_id, char *name, size_t name_size);


int p2p_take_new_friend(void);


bool p2p_text_mentions(const char *text);


bool p2p_take_mention(int *channel_id, char *sender, size_t sender_size,
                      char *text, size_t text_size);


void p2p_decline_call(int channel_id);


char *p2p_voice_data(int channel_id, int message_id);


int p2p_forward_message(P2PClient *client, int source_channel, int message_id,
                        int dest_channel);


int p2p_attachment(int channel_id, int message_id, int index, char *out, size_t size);
int p2p_download_percent(int channel_id, int message_id, int index);
bool p2p_transfer_progress(int *out_percent, int *out_done_bytes,
                           int *out_total_bytes, bool *out_is_upload);

void p2p_shutdown(P2PClient *client);


bool p2p_factory_reset(P2PClient *client);

/* Peer identity fingerprint inspection & explicit user verification. */
bool p2p_get_peer_id_by_user_id(int user_id, char *out, size_t out_size);
bool p2p_get_peer_fingerprint(const char *peer_id,
                              char *out_fp, size_t out_fp_size,
                              bool *out_verified);
bool p2p_verify_peer_fingerprint(const char *peer_id, const char *expected_fp);

#endif
