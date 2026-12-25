#ifndef AROMA_COMMUNITY_CHAT_MEDIA_IO_H
#define AROMA_COMMUNITY_CHAT_MEDIA_IO_H

#include "webrtc_engine.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct MediaIo MediaIo;

MediaIo *media_io_create(AromaWebRtc *rtc);
void media_io_destroy(MediaIo *io);

void media_io_start(MediaIo *io);
void media_io_stop(MediaIo *io);

void media_io_set_muted(MediaIo *io, bool muted);
void media_io_set_deafened(MediaIo *io, bool deafened);
bool media_io_set_camera_enabled(MediaIo *io, bool enabled);

int media_io_get_local_audio_level(MediaIo *io);
int media_io_get_peer_audio_level(MediaIo *io, int user_id);
bool media_io_has_audio_device(MediaIo *io);


bool media_io_take_local_video_frame(MediaIo *io, uint64_t *in_out_seq,
                                     uint8_t *out_rgba, int max_bytes,
                                     int *out_w, int *out_h);


bool media_io_take_remote_video_frame(MediaIo *io, uint64_t *in_out_seq,
                                      int *out_user_id, uint8_t *out_rgba,
                                      int max_bytes, int *out_w, int *out_h);

#endif
