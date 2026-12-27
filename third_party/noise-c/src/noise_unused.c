/* Noise-C keeps a static algorithm registry.  Ember only negotiates
 * Noise_XX_25519_ChaChaPoly_SHA256, so the unused factories are explicit
 * fail-closed stubs instead of pulling in additional crypto code. */
#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wmissing-prototypes"
#endif
#include "internal.h"
NoiseCipherState *noise_aesgcm_new_ref(void) { return NULL; }
NoiseCipherState *noise_aesgcm_new_sodium(void) { return NULL; }
NoiseHashState *noise_blake2s_new(void) { return NULL; }
NoiseHashState *noise_blake2b_new(void) { return NULL; }
NoiseHashState *noise_sha512_new(void) { return NULL; }
NoiseDHState *noise_curve448_new(void) { return NULL; }
NoiseDHState *noise_newhope_new(void) { return NULL; }
NoiseSignState *noise_ed25519_new(void) { return NULL; }
