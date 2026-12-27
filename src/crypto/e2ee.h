#ifndef AROMA_E2EE_H
#define AROMA_E2EE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define E2EE_KEY_LEN 32
#define E2EE_NONCE_LEN 12
#define E2EE_TAG_LEN 16
#define E2EE_NOISE_HASH_LEN 32
#define E2EE_NOISE_PROTOCOL_NAME "Noise_XX_25519_ChaChaPoly_SHA256"
#define E2EE_NOISE_MAX_MSG 65535
#define E2EE_NOISE_MAX_MSGS (1ULL << 24)
#define E2EE_NOISE_REKEY_WARN (1ULL << 23)

typedef enum E2EENoiseAction {
    E2EE_NOISE_FAILED = -1,
    E2EE_NOISE_WRITE = 1,
    E2EE_NOISE_READ = 2,
    E2EE_NOISE_SPLIT = 3,
    E2EE_NOISE_READY = 4
} E2EENoiseAction;

typedef struct E2EENoiseSession {
    void *handshake;
    void *send_cipher;
    void *recv_cipher;
    bool initiator;
    bool ready;
    bool failed;
    uint8_t remote_pub[E2EE_KEY_LEN];
    bool has_remote_pub;
    uint8_t handshake_hash[E2EE_NOISE_HASH_LEN];
    uint64_t send_count;
    uint64_t recv_count;
} E2EENoiseSession;

bool e2ee_init(void);
bool e2ee_random_bytes(uint8_t *out, size_t len);
bool e2ee_x25519_keypair(uint8_t priv[E2EE_KEY_LEN], uint8_t pub[E2EE_KEY_LEN]);
bool e2ee_x25519_public_from_private(uint8_t pub[E2EE_KEY_LEN],
                                     const uint8_t priv[E2EE_KEY_LEN]);
bool e2ee_x25519_shared(uint8_t out[E2EE_KEY_LEN],
                        const uint8_t priv[E2EE_KEY_LEN],
                        const uint8_t peer_pub[E2EE_KEY_LEN]);
void e2ee_secure_zero(void *p, size_t n);
bool e2ee_ct_equal(const uint8_t *a, const uint8_t *b, size_t n);

void e2ee_sha256(const uint8_t *data, size_t len, uint8_t out[32]);
void e2ee_hmac_sha256(const uint8_t *key, size_t key_len,
                      const uint8_t *data, size_t data_len,
                      uint8_t out[32]);
bool e2ee_hkdf_sha256(const uint8_t *ikm, size_t ikm_len,
                      const uint8_t *salt, size_t salt_len,
                      const uint8_t *info, size_t info_len,
                      uint8_t *out, size_t out_len);

bool e2ee_derive_session_key(uint8_t key[E2EE_KEY_LEN],
                             const uint8_t my_priv[E2EE_KEY_LEN],
                             const uint8_t peer_pub[E2EE_KEY_LEN],
                             const char *context);

bool e2ee_chacha20_poly1305_encrypt(const uint8_t key[E2EE_KEY_LEN],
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

/* Authenticated Noise_XX_25519_ChaChaPoly_SHA256 transport session */
bool e2ee_noise_init(E2EENoiseSession *session, bool initiator,
                     const uint8_t local_priv[E2EE_KEY_LEN],
                     const uint8_t *prologue, size_t prologue_len);
void e2ee_noise_free(E2EENoiseSession *session);
E2EENoiseAction e2ee_noise_action(const E2EENoiseSession *session);
bool e2ee_noise_write_msg(E2EENoiseSession *session,
                          const uint8_t *payload, size_t payload_len,
                          uint8_t *out, size_t out_cap, size_t *out_len);
bool e2ee_noise_read_msg(E2EENoiseSession *session,
                         const uint8_t *msg, size_t msg_len,
                         uint8_t *out_payload, size_t out_cap,
                         size_t *out_payload_len);
bool e2ee_noise_split(E2EENoiseSession *session);
bool e2ee_noise_encrypt(E2EENoiseSession *session,
                        const uint8_t *pt, size_t pt_len,
                        uint8_t *out, size_t out_cap, size_t *out_len);
bool e2ee_noise_decrypt(E2EENoiseSession *session,
                        const uint8_t *ct, size_t ct_len,
                        uint8_t *out, size_t out_cap, size_t *out_len);
bool e2ee_noise_is_ready(const E2EENoiseSession *session);
bool e2ee_noise_needs_rekey(const E2EENoiseSession *session);
bool e2ee_noise_get_remote_pub(const E2EENoiseSession *session,
                               uint8_t out[E2EE_KEY_LEN]);
bool e2ee_noise_get_handshake_hash(const E2EENoiseSession *session,
                                   uint8_t out[E2EE_NOISE_HASH_LEN]);

/* Compute a short hex fingerprint of a peer public key (safe for logs/UI). */
void e2ee_key_fingerprint(const uint8_t pub[E2EE_KEY_LEN],
                          char *out, size_t out_size);

#endif
