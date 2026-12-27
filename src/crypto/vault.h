#ifndef EMBER_VAULT_H
#define EMBER_VAULT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Initialise the per-profile master key.  The master key is held by the
 * platform keystore (Android Keystore, libsecret/Secret Service on Linux,
 * DPAPI on Windows); only AEAD ciphertext is written below data_dir. */
bool vault_init(const char *data_dir, char *error, size_t error_size);
void vault_shutdown(void);
bool vault_is_ready(void);

/* Remove the OS key-store entry and all wrapped-key artefacts. */
bool vault_wipe(const char *data_dir);

/* XChaCha20-Poly1305 using a fresh 192-bit nonce.  Output is nonce || tag+ct.
 * AAD is authenticated and should include the file/record domain. */
bool vault_encrypt(const uint8_t *plain, size_t plain_len,
                   const uint8_t *aad, size_t aad_len,
                   uint8_t **out, size_t *out_len);
bool vault_decrypt(const uint8_t *enc, size_t enc_len,
                   const uint8_t *aad, size_t aad_len,
                   uint8_t **out, size_t *out_len);

/* Encrypted private files (identity.key, encrypted attachments, ...).
 * Returns 1 on success, 0 if the file does not exist, -1 on authentication or
 * I/O failure.  Failure is never treated as "generate a new key" by callers
 * that already have ciphertext. */
int vault_save_private(const char *data_dir, const char *name,
                       const uint8_t *plain, size_t plain_len,
                       const char *domain);
int vault_load_private(const char *data_dir, const char *name,
                       const char *domain, uint8_t **out, size_t *out_len);

/* Overwrite (best effort, including sparse/allocation blocks), fsync, and
 * unlink.  Used for legacy plaintext migration and factory reset. */
bool vault_secure_delete(const char *path);

#endif
