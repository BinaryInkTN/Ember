#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif

#include "win_audio.h"

#include <windows.h>
#include <mmsystem.h>
#include <stdlib.h>
#include <string.h>

#define WIN_CAP_BUFFERS 4
#define WIN_PLAY_BUFFERS 4

struct WinCapture {
    HWAVEIN hwi;
    WAVEHDR hdr[WIN_CAP_BUFFERS];
    int16_t *buf[WIN_CAP_BUFFERS];
    int buf_frames;
    int rate;
    int ch;

    CRITICAL_SECTION lock;
    CONDITION_VARIABLE cond;
    int16_t *ring;
    size_t ring_cap; /* frames */
    size_t head;
    size_t tail;
    size_t used;
    bool closing;
    volatile LONG cb_active;
};

struct WinPlayback {
    HWAVEOUT hwo;
    WAVEHDR hdr[WIN_PLAY_BUFFERS];
    int16_t *buf[WIN_PLAY_BUFFERS];
    bool busy[WIN_PLAY_BUFFERS];
    int chunk_frames;
    int rate;
    int ch;
};

static UINT win_device_id(int device_index, bool input)
{
    UINT count = input ? waveInGetNumDevs() : waveOutGetNumDevs();
    if (device_index >= 0 && (UINT)device_index < count)
        return (UINT)device_index;
    return WAVE_MAPPER;
}

static void capture_rearm(WinCapture *cap, WAVEHDR *h)
{
    h->dwFlags &= ~WHDR_DONE;
    h->dwBytesRecorded = 0;
    MMRESULT mr = waveInAddBuffer(cap->hwi, h, sizeof(WAVEHDR));
    if (mr == MMSYSERR_NOERROR)
        return;
    if (h->dwFlags & WHDR_PREPARED) {
        waveInUnprepareHeader(cap->hwi, h, sizeof(WAVEHDR));
        if (waveInPrepareHeader(cap->hwi, h, sizeof(WAVEHDR)) ==
            MMSYSERR_NOERROR)
            (void)waveInAddBuffer(cap->hwi, h, sizeof(WAVEHDR));
    }
}

static void capture_wait_callbacks(WinCapture *cap)
{
    for (int t = 0; t < 500 &&
                    InterlockedCompareExchange(&cap->cb_active, 0, 0) > 0;
         ++t)
        Sleep(1);
}

static void CALLBACK capture_proc(HWAVEIN hwi, UINT msg, DWORD_PTR inst,
                                  DWORD_PTR param1, DWORD_PTR param2)
{
    (void)param2;
    WinCapture *cap = (WinCapture *)inst;
    if (!cap || msg != WIM_DATA)
        return;
    InterlockedIncrement(&cap->cb_active);
    WAVEHDR *h = (WAVEHDR *)param1;
    bool closing = true;
    if (h) {
        EnterCriticalSection(&cap->lock);
        closing = cap->closing;
        if (!closing && h->dwBytesRecorded > 0) {
            const int16_t *src = (const int16_t *)h->lpData;
            size_t frames =
                (size_t)h->dwBytesRecorded / (sizeof(int16_t) * (size_t)cap->ch);
            for (size_t f = 0; f < frames; ++f) {
                if (cap->used >= cap->ring_cap) {
                    cap->tail = (cap->tail + 1) % cap->ring_cap;
                    cap->used--;
                }
                for (int c = 0; c < cap->ch; ++c)
                    cap->ring[cap->head * (size_t)cap->ch + (size_t)c] =
                        src[f * (size_t)cap->ch + (size_t)c];
                cap->head = (cap->head + 1) % cap->ring_cap;
                cap->used++;
            }
            WakeAllConditionVariable(&cap->cond);
        }
        LeaveCriticalSection(&cap->lock);
        if (!closing)
            capture_rearm(cap, h);
    }
    (void)hwi;
    InterlockedDecrement(&cap->cb_active);
}

WinCapture *win_audio_capture_open(int sample_rate, int channels,
                                   int device_index, int buffer_frames)
{
    if (sample_rate <= 0 || (channels != 1 && channels != 2))
        return NULL;
    WinCapture *cap = (WinCapture *)calloc(1, sizeof(*cap));
    if (!cap)
        return NULL;
    InitializeCriticalSection(&cap->lock);
    InitializeConditionVariable(&cap->cond);
    cap->rate = sample_rate;
    cap->ch = channels;
    cap->buf_frames = buffer_frames > 0 ? buffer_frames : sample_rate / 100;
    if (cap->buf_frames < 80)
        cap->buf_frames = 80;
    if (cap->buf_frames > sample_rate / 20)
        cap->buf_frames = sample_rate / 20;
    if (cap->buf_frames < 80)
        cap->buf_frames = 80;
    cap->ring_cap = (size_t)sample_rate * 2u; /* two seconds */
    cap->ring = (int16_t *)malloc(cap->ring_cap * (size_t)channels *
                                  sizeof(int16_t));
    if (!cap->ring)
        goto fail;

    WAVEFORMATEX fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = (WORD)channels;
    fmt.nSamplesPerSec = (DWORD)sample_rate;
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = (WORD)(channels * 2);
    fmt.nAvgBytesPerSec = fmt.nSamplesPerSec * fmt.nBlockAlign;
    fmt.cbSize = 0;

    UINT dev = win_device_id(device_index, true);
    MMRESULT mr = waveInOpen(&cap->hwi, dev, &fmt,
                             (DWORD_PTR)capture_proc, (DWORD_PTR)cap,
                             CALLBACK_FUNCTION);
    if (mr != MMSYSERR_NOERROR && dev != WAVE_MAPPER)
        mr = waveInOpen(&cap->hwi, WAVE_MAPPER, &fmt,
                        (DWORD_PTR)capture_proc, (DWORD_PTR)cap,
                        CALLBACK_FUNCTION);
    if (mr != MMSYSERR_NOERROR) {
        cap->hwi = NULL;
        goto fail;
    }

    int added = 0;
    for (int i = 0; i < WIN_CAP_BUFFERS; ++i) {
        cap->buf[i] = (int16_t *)calloc((size_t)cap->buf_frames * (size_t)channels,
                                        sizeof(int16_t));
        if (!cap->buf[i])
            break;
        memset(&cap->hdr[i], 0, sizeof(cap->hdr[i]));
        cap->hdr[i].lpData = (LPSTR)cap->buf[i];
        cap->hdr[i].dwBufferLength =
            (DWORD)((size_t)cap->buf_frames * (size_t)channels * sizeof(int16_t));
        if (waveInPrepareHeader(cap->hwi, &cap->hdr[i], sizeof(WAVEHDR)) !=
            MMSYSERR_NOERROR)
            break;
        if (waveInAddBuffer(cap->hwi, &cap->hdr[i], sizeof(WAVEHDR)) !=
            MMSYSERR_NOERROR) {
            waveInUnprepareHeader(cap->hwi, &cap->hdr[i], sizeof(WAVEHDR));
            break;
        }
        added++;
    }
    if (added == 0)
        goto fail_close;
    if (waveInStart(cap->hwi) != MMSYSERR_NOERROR)
        goto fail_close;
    return cap;

fail_close:
    EnterCriticalSection(&cap->lock);
    cap->closing = true;
    LeaveCriticalSection(&cap->lock);
    waveInStop(cap->hwi);
    waveInReset(cap->hwi);
    capture_wait_callbacks(cap);
    for (int i = 0; i < WIN_CAP_BUFFERS; ++i) {
        if (cap->buf[i] && (cap->hdr[i].dwFlags & WHDR_PREPARED)) {
            for (int t = 0; t < 200; ++t) {
                MMRESULT mr = waveInUnprepareHeader(cap->hwi, &cap->hdr[i],
                                                    sizeof(WAVEHDR));
                if (mr != WAVERR_STILLPLAYING)
                    break;
                Sleep(1);
            }
        }
        free(cap->buf[i]);
    }
    waveInClose(cap->hwi);
    capture_wait_callbacks(cap);
    cap->hwi = NULL;
fail:
    free(cap->ring);
    DeleteCriticalSection(&cap->lock);
    free(cap);
    return NULL;
}

size_t win_audio_capture_read(WinCapture *cap, int16_t *pcm, size_t frames,
                              int timeout_ms)
{
    if (!cap || !pcm || frames == 0)
        return 0;
    size_t want = frames;
    if (want > cap->ring_cap)
        want = cap->ring_cap;
    EnterCriticalSection(&cap->lock);
    DWORD start = GetTickCount();
    while (!cap->closing && cap->used < want) {
        if (timeout_ms >= 0) {
            DWORD elapsed = GetTickCount() - start;
            if (elapsed >= (DWORD)timeout_ms)
                break;
            DWORD wait = (DWORD)timeout_ms - elapsed;
            if (!SleepConditionVariableCS(&cap->cond, &cap->lock, wait)) {
                if (GetLastError() == ERROR_TIMEOUT)
                    break;
            }
        } else {
            SleepConditionVariableCS(&cap->cond, &cap->lock, INFINITE);
        }
    }
    size_t got = (cap->used >= want) ? want : 0;
    if (got > 0) {
        size_t first = cap->ring_cap - cap->tail;
        if (first > got)
            first = got;
        size_t stride = (size_t)cap->ch;
        memcpy(pcm, cap->ring + cap->tail * stride,
               first * stride * sizeof(int16_t));
        if (first < got)
            memcpy(pcm + first * stride, cap->ring,
                   (got - first) * stride * sizeof(int16_t));
        cap->tail = (cap->tail + got) % cap->ring_cap;
        cap->used -= got;
    }
    LeaveCriticalSection(&cap->lock);
    return got;
}

void win_audio_capture_close(WinCapture *cap)
{
    if (!cap)
        return;
    EnterCriticalSection(&cap->lock);
    cap->closing = true;
    WakeAllConditionVariable(&cap->cond);
    LeaveCriticalSection(&cap->lock);

    if (cap->hwi) {
        waveInStop(cap->hwi);
        waveInReset(cap->hwi);
        capture_wait_callbacks(cap);
        waveInReset(cap->hwi);
        for (int i = 0; i < WIN_CAP_BUFFERS; ++i) {
            if (cap->hdr[i].dwFlags & WHDR_PREPARED) {
                for (int t = 0; t < 200; ++t) {
                    MMRESULT mr = waveInUnprepareHeader(
                        cap->hwi, &cap->hdr[i], sizeof(WAVEHDR));
                    if (mr != WAVERR_STILLPLAYING)
                        break;
                    Sleep(1);
                }
            }
        }
        for (int t = 0; t < 50; ++t) {
            if (waveInClose(cap->hwi) == MMSYSERR_NOERROR) {
                cap->hwi = NULL;
                break;
            }
            waveInReset(cap->hwi);
            Sleep(2);
        }
        capture_wait_callbacks(cap);
    }
    for (int i = 0; i < WIN_CAP_BUFFERS; ++i)
        free(cap->buf[i]);
    free(cap->ring);
    DeleteCriticalSection(&cap->lock);
    free(cap);
}

WinPlayback *win_audio_play_open(int sample_rate, int channels,
                                 int device_index)
{
    if (sample_rate <= 0 || (channels != 1 && channels != 2))
        return NULL;
    WinPlayback *play = (WinPlayback *)calloc(1, sizeof(*play));
    if (!play)
        return NULL;
    play->rate = sample_rate;
    play->ch = channels;
    play->chunk_frames = sample_rate / 50; /* 20ms buffers */
    if (play->chunk_frames < 160)
        play->chunk_frames = 160;
    if (play->chunk_frames > 1920)
        play->chunk_frames = 1920;

    WAVEFORMATEX fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.wFormatTag = WAVE_FORMAT_PCM;
    fmt.nChannels = (WORD)channels;
    fmt.nSamplesPerSec = (DWORD)sample_rate;
    fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = (WORD)(channels * 2);
    fmt.nAvgBytesPerSec = fmt.nSamplesPerSec * fmt.nBlockAlign;

    UINT dev = win_device_id(device_index, false);
    MMRESULT mr = waveOutOpen(&play->hwo, dev, &fmt, 0, 0, CALLBACK_NULL);
    if (mr != MMSYSERR_NOERROR && dev != WAVE_MAPPER)
        mr = waveOutOpen(&play->hwo, WAVE_MAPPER, &fmt, 0, 0, CALLBACK_NULL);
    if (mr != MMSYSERR_NOERROR) {
        play->hwo = NULL;
        free(play);
        return NULL;
    }

    for (int i = 0; i < WIN_PLAY_BUFFERS; ++i) {
        play->buf[i] = (int16_t *)calloc(
            (size_t)play->chunk_frames * (size_t)channels, sizeof(int16_t));
        if (!play->buf[i] || !play->hwo) {
            win_audio_play_flush(play);
            if (play->hwo)
                waveOutClose(play->hwo);
            for (int j = 0; j < WIN_PLAY_BUFFERS; ++j)
                free(play->buf[j]);
            free(play);
            return NULL;
        }
    }
    return play;
}

static bool play_take_slot(WinPlayback *play, int *out_idx)
{
    for (int i = 0; i < WIN_PLAY_BUFFERS; ++i) {
        if (!play->busy[i]) {
            *out_idx = i;
            return true;
        }
    }
    for (int i = 0; i < WIN_PLAY_BUFFERS; ++i) {
        if (!play->busy[i] || !(play->hdr[i].dwFlags & WHDR_DONE))
            continue;
        MMRESULT mr = MMSYSERR_NOERROR;
        if (play->hdr[i].dwFlags & WHDR_PREPARED)
            mr = waveOutUnprepareHeader(play->hwo, &play->hdr[i],
                                        sizeof(WAVEHDR));
        if (mr == WAVERR_STILLPLAYING)
            continue;
        play->busy[i] = false;
        *out_idx = i;
        return true;
    }
    return false;
}

bool win_audio_play_write(WinPlayback *play, const int16_t *pcm, size_t frames)
{
    if (!play || !play->hwo || !pcm || frames == 0)
        return false;
    size_t done = 0;
    DWORD start = GetTickCount();
    while (done < frames) {
        int slot = -1;
        if (!play_take_slot(play, &slot)) {
            if (GetTickCount() - start > 3000)
                return false;
            Sleep(1);
            continue;
        }
        size_t n = frames - done;
        if (n > (size_t)play->chunk_frames)
            n = (size_t)play->chunk_frames;
        size_t samples = n * (size_t)play->ch;
        memcpy(play->buf[slot], pcm + done * (size_t)play->ch,
               samples * sizeof(int16_t));
        WAVEHDR *h = &play->hdr[slot];
        memset(h, 0, sizeof(*h));
        h->lpData = (LPSTR)play->buf[slot];
        h->dwBufferLength = (DWORD)(samples * sizeof(int16_t));
        if (waveOutPrepareHeader(play->hwo, h, sizeof(WAVEHDR)) !=
            MMSYSERR_NOERROR)
            return false;
        if (waveOutWrite(play->hwo, h, sizeof(WAVEHDR)) != MMSYSERR_NOERROR) {
            waveOutUnprepareHeader(play->hwo, h, sizeof(WAVEHDR));
            return false;
        }
        play->busy[slot] = true;
        done += n;
    }
    return true;
}

void win_audio_play_drain(WinPlayback *play)
{
    if (!play || !play->hwo)
        return;
    for (int t = 0; t < 5000; ++t) {
        bool any = false;
        for (int i = 0; i < WIN_PLAY_BUFFERS; ++i) {
            if (!play->busy[i])
                continue;
            if (!(play->hdr[i].dwFlags & WHDR_DONE)) {
                any = true;
                continue;
            }
            if (play->hdr[i].dwFlags & WHDR_PREPARED)
                (void)waveOutUnprepareHeader(play->hwo, &play->hdr[i],
                                             sizeof(WAVEHDR));
            play->busy[i] = false;
        }
        if (!any)
            return;
        Sleep(1);
    }
    win_audio_play_flush(play);
}

void win_audio_play_flush(WinPlayback *play)
{
    if (!play || !play->hwo)
        return;
    waveOutReset(play->hwo);
    for (int i = 0; i < WIN_PLAY_BUFFERS; ++i) {
        if (!play->busy[i])
            continue;
        for (int t = 0; t < 500; ++t) {
            if (play->hdr[i].dwFlags & WHDR_PREPARED) {
                MMRESULT mr = waveOutUnprepareHeader(play->hwo, &play->hdr[i],
                                                     sizeof(WAVEHDR));
                if (mr == WAVERR_STILLPLAYING) {
                    Sleep(1);
                    continue;
                }
            }
            break;
        }
        play->busy[i] = false;
    }
}

void win_audio_play_close(WinPlayback *play)
{
    if (!play)
        return;
    if (play->hwo) {
        win_audio_play_flush(play);
        for (int t = 0; t < 50; ++t) {
            if (waveOutClose(play->hwo) == MMSYSERR_NOERROR) {
                play->hwo = NULL;
                break;
            }
            waveOutReset(play->hwo);
            Sleep(2);
        }
    }
    for (int i = 0; i < WIN_PLAY_BUFFERS; ++i)
        free(play->buf[i]);
    free(play);
}

#endif /* _WIN32 */
