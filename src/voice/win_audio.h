#ifndef EMBER_WIN_AUDIO_H
#define EMBER_WIN_AUDIO_H

#ifdef _WIN32

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct WinCapture WinCapture;
typedef struct WinPlayback WinPlayback;

/* Capture/playback use 16-bit signed native-endian PCM through winmm.
 * device_index < 0 selects the system default mapper device. */
WinCapture *win_audio_capture_open(int sample_rate, int channels,
                                   int device_index, int buffer_frames);
size_t win_audio_capture_read(WinCapture *cap, int16_t *pcm, size_t frames,
                              int timeout_ms);
void win_audio_capture_close(WinCapture *cap);

WinPlayback *win_audio_play_open(int sample_rate, int channels,
                                 int device_index);
bool win_audio_play_write(WinPlayback *play, const int16_t *pcm, size_t frames);
void win_audio_play_drain(WinPlayback *play);
void win_audio_play_flush(WinPlayback *play);
void win_audio_play_close(WinPlayback *play);

#endif /* _WIN32 */
#endif /* EMBER_WIN_AUDIO_H */
