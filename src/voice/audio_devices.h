#ifndef AROMA_AUDIO_DEVICES_H
#define AROMA_AUDIO_DEVICES_H

#include <stdbool.h>

void audio_devices_refresh(void);
void audio_devices_refresh_async(void);

int audio_input_count(void);
int audio_input_selected_index(void);
const char *audio_input_desc_at(int index);
const char *audio_input_selected_name(void);
const char *audio_input_selected_desc(void);
void audio_input_select(int index);
void audio_input_cycle(void);

int audio_output_count(void);
int audio_output_selected_index(void);
const char *audio_output_desc_at(int index);
const char *audio_output_selected_name(void);
const char *audio_output_selected_desc(void);
void audio_output_select(int index);
void audio_output_cycle(void);

#endif
