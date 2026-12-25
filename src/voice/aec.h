#ifndef AROMA_AEC_H
#define AROMA_AEC_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>


typedef struct Aec Aec;


Aec *aec_create(int capture_rate_hz);
void aec_destroy(Aec *aec);


void aec_far_end(const int16_t *pcm, size_t samples);


void aec_process(Aec *aec, int16_t *pcm, size_t samples);
void aec_set_enabled(bool enabled);
bool aec_is_enabled(void);
#endif
