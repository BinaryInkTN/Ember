#ifndef AROMA_COMMUNITY_CHAT_ANDROID_AUDIO_H
#define AROMA_COMMUNITY_CHAT_ANDROID_AUDIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>


typedef struct AndroidRecorder AndroidRecorder;


AndroidRecorder *android_recorder_open(int sample_rate_hz);
void android_recorder_close(AndroidRecorder *recorder);


size_t android_recorder_read(AndroidRecorder *recorder, int16_t *pcm,
                             size_t frames, int timeout_ms);


bool android_audio_output_open(int sample_rate_hz, int channels);
void android_audio_output_close(void);
void android_audio_output_write(const int16_t *pcm, size_t frames);
void android_audio_output_flush(void);
void android_audio_set_earpiece(bool enabled);
bool android_audio_is_earpiece(void);
void android_audio_clear_route(void);
void android_clear_sensitive_cache(void);
int android_nav_bottom_inset_dp(void);
int android_top_inset_dp(void);
int android_window_width_dp(void);
int android_window_height_dp(void);
void android_optimize_image(const char *src_path, char *out_path, size_t out_size);

#endif
