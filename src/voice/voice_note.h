#ifndef AROMA_VOICE_NOTE_H
#define AROMA_VOICE_NOTE_H
#include <stdbool.h>
#define VOICE_NOTE_MAX_MS 30000
bool voice_note_start(void);
bool voice_note_recording(void);
bool voice_note_full(void);
char *voice_note_stop(int *ms);
void voice_note_cancel(void);
void voice_note_play(const char *b64, int from_ms);
void voice_note_halt(void);
bool voice_note_playing(void);
int voice_note_position(void);
#endif
