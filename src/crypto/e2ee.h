#ifndef AROMA_E2EE_H
#define AROMA_E2EE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define E2EE_KEY_LEN 32
#define E2EE_NONCE_LEN 12
#define E2EE_TAG_LEN 16

bool e2ee_random_bytes(uint8_t *out, size_t len);
void e2ee_x25519_keypair(uint8_t priv[E2EE_KEY_LEN], uint8_t pub[E2EE_KEY_LEN]);
bool e2ee_x25519_shared(uint8_t out[E2EE_KEY_LEN],
                        const uint8_t priv[E2EE_KEY_LEN],
                        const uint8_t peer_pub[E2EE_KEY_LEN]);

void e2ee_sha256(const uint8_t *data, size_t len, uint8_t out[32]);
void e2ee_hmac_sha256(const uint8_t *key, size_t key_len,
                      const uint8_t *data, size_t data_len,
                      uint8_t out[32]);
void e2ee_hkdf_sha256(const uint8_t *ikm, size_t ikm_len,
                      const uint8_t *salt, size_t salt_len,
                      const uint8_t *info, size_t info_len,
                      uint8_t *out, size_t out_len);

bool e2ee_derive_session_key(uint8_t key[E2EE_KEY_LEN],
                             const uint8_t my_priv[E2EE_KEY_LEN],
                             const uint8_t peer_pub[E2EE_KEY_LEN],
                             const char *context);

void e2ee_chacha20_poly1305_encrypt(const uint8_t key[E2EE_KEY_LEN],
                                    const uint8_t nonce[E2EE_NONCE_LEN],
                                    const uint8_t *aad, size_t aad_len,
                                    const uint8_t *pt, size_t pt_len,
                                    uint8_t *ct, uint8_t tag[E2EE_TAG_LEN]);

bool e2ee_chacha20_poly1305_decrypt(const uint8_t key[E2EE_KEY_LEN],
                                    const uint8_t nonce[E2EE_NONCE_LEN],
                                    const uint8_t *aad, size_t aad_len,
                                    const uint8_t *ct, size_t ct_len,
                                    const uint8_t tag[E2EE_TAG_LEN],
                                    uint8_t *pt);

size_t e2ee_base64_encode(const uint8_t *in, size_t len, char *out, size_t out_size);
int e2ee_base64_decode(const char *in, uint8_t *out, size_t out_size);

bool e2ee_encrypt_text(const uint8_t key[E2EE_KEY_LEN],
                       const char *plaintext,
                       char *nonce_b64, size_t nonce_b64_size,
                       char *ct_b64, size_t ct_b64_size);

bool e2ee_decrypt_text(const uint8_t key[E2EE_KEY_LEN],
                       const char *nonce_b64,
                       const char *ct_b64,
                       char *out, size_t out_size);

#endif
