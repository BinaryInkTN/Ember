#ifndef AROMA_NOISE_SUPPRESS_H
#define AROMA_NOISE_SUPPRESS_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>


typedef struct NoiseSuppressor NoiseSuppressor;

NoiseSuppressor *ns_create(int sample_rate_hz);
void ns_destroy(NoiseSuppressor *ns);

void ns_process(NoiseSuppressor *ns, int16_t *pcm, size_t samples);
void ns_set_enabled(bool enabled);
bool ns_is_enabled(void);
#endif
