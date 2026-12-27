#include "e2ee.h"

#include <noise/protocol.h>
#include <sodium.h>

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#endif

static bool g_noise_initialized = false;

bool e2ee_init(void)
{
    if (sodium_init() < 0)
        return false;
    if (!g_noise_initialized) {
        if (noise_init() != NOISE_ERROR_NONE)
            return false;
        g_noise_initialized = true;
    }
    return true;
}

void e2ee_secure_zero(void *p, size_t n)
{
    if (p && n > 0)
        sodium_memzero(p, n);
}

bool e2ee_ct_equal(const uint8_t *a, const uint8_t *b, size_t n)
{
    if (!a || !b)
        return false;
    return sodium_memcmp(a, b, n) == 0;
}

bool e2ee_random_bytes(uint8_t *out, size_t len)
{
    if (!out || len == 0)
        return false;
    if (!e2ee_init())
        return false;
    randombytes_buf(out, len);
    return true;
}

bool e2ee_x25519_keypair(uint8_t priv[E2EE_KEY_LEN], uint8_t pub[E2EE_KEY_LEN])
{
    if (!priv || !pub)
        return false;
    if (!e2ee_random_bytes(priv, E2EE_KEY_LEN)) {
        e2ee_secure_zero(priv, E2EE_KEY_LEN);
        e2ee_secure_zero(pub, E2EE_KEY_LEN);
        return false;
    }
    priv[0] &= 248;
    priv[31] = (uint8_t)((priv[31] & 127) | 64);
    if (crypto_scalarmult_curve25519_base(pub, priv) != 0 ||
        sodium_is_zero(pub, E2EE_KEY_LEN) != 0) {
        e2ee_secure_zero(priv, E2EE_KEY_LEN);
        e2ee_secure_zero(pub, E2EE_KEY_LEN);
        return false;
    }
    return true;
}

bool e2ee_x25519_public_from_private(uint8_t pub[E2EE_KEY_LEN],
                                     const uint8_t priv[E2EE_KEY_LEN])
{
    if (!pub || !priv || !e2ee_init())
        return false;
    if (crypto_scalarmult_curve25519_base(pub, priv) != 0) {
        e2ee_secure_zero(pub, E2EE_KEY_LEN);
        return false;
    }
    return true;
}

bool e2ee_x25519_shared(uint8_t out[E2EE_KEY_LEN],
                        const uint8_t priv[E2EE_KEY_LEN],
                        const uint8_t peer_pub[E2EE_KEY_LEN])
{
    if (!out || !priv || !peer_pub || !e2ee_init())
        return false;
    if (crypto_scalarmult_curve25519(out, priv, peer_pub) != 0) {
        e2ee_secure_zero(out, E2EE_KEY_LEN);
        return false;
    }
    return sodium_is_zero(out, E2EE_KEY_LEN) == 0;
}

void e2ee_sha256(const uint8_t *data, size_t len, uint8_t out[32])
{
    if (!out)
        return;
    if (!e2ee_init()) {
        e2ee_secure_zero(out, 32);
        return;
    }
    static const uint8_t empty = 0;
    crypto_hash_sha256(out, data ? data : &empty,
                       (unsigned long long)(data ? len : 0));
}

void e2ee_hmac_sha256(const uint8_t *key, size_t key_len,
                      const uint8_t *data, size_t data_len,
                      uint8_t out[32])
{
    if (!out)
        return;
    if (!e2ee_init()) {
        e2ee_secure_zero(out, 32);
        return;
    }
    crypto_auth_hmacsha256_state st;
    static const uint8_t empty = 0;
    crypto_auth_hmacsha256_init(&st, key ? key : &empty, key ? key_len : 0);
    if (data && data_len > 0)
        crypto_auth_hmacsha256_update(&st, data, (unsigned long long)data_len);
    crypto_auth_hmacsha256_final(&st, out);
    e2ee_secure_zero(&st, sizeof(st));
}

bool e2ee_hkdf_sha256(const uint8_t *ikm, size_t ikm_len,
                      const uint8_t *salt, size_t salt_len,
                      const uint8_t *info, size_t info_len,
                      uint8_t *out, size_t out_len)
{
    if (!out || out_len == 0 || out_len > 255U * 32U || !e2ee_init())
        return false;
    uint8_t prk[crypto_kdf_hkdf_sha256_KEYBYTES];
    static const uint8_t empty = 0;
    crypto_kdf_hkdf_sha256_extract(prk,
                                   salt ? salt : &empty,
                                   salt ? salt_len : 0,
                                   ikm ? ikm : &empty,
                                   ikm ? ikm_len : 0);
    int rc = crypto_kdf_hkdf_sha256_expand(out, out_len,
                                           (const char *)(info ? info : &empty),
                                           info ? info_len : 0,
                                           prk);
    e2ee_secure_zero(prk, sizeof(prk));
    return rc == 0;
}

bool e2ee_derive_session_key(uint8_t key[E2EE_KEY_LEN],
                             const uint8_t my_priv[E2EE_KEY_LEN],
                             const uint8_t peer_pub[E2EE_KEY_LEN],
                             const char *context)
{
    if (!key || !my_priv || !peer_pub)
        return false;
    uint8_t shared[E2EE_KEY_LEN];
    if (!e2ee_x25519_shared(shared, my_priv, peer_pub))
        return false;
    static const uint8_t salt[] = "ember-e2ee-v1";
    const char *info = context ? context : "dm";
    bool ok = e2ee_hkdf_sha256(shared, E2EE_KEY_LEN, salt, sizeof(salt) - 1,
                               (const uint8_t *)info, strlen(info),
                               key, E2EE_KEY_LEN);
    e2ee_secure_zero(shared, sizeof(shared));
    if (!ok)
        e2ee_secure_zero(key, E2EE_KEY_LEN);
    return ok;
}

bool e2ee_chacha20_poly1305_encrypt(const uint8_t key[E2EE_KEY_LEN],
                                    const uint8_t nonce[E2EE_NONCE_LEN],
                                    const uint8_t *aad, size_t aad_len,
                                    const uint8_t *pt, size_t pt_len,
                                    uint8_t *ct, uint8_t tag[E2EE_TAG_LEN])
{
    if (!key || !nonce || !tag || (pt_len > 0 && (!pt || !ct)) ||
        (aad_len > 0 && !aad) || !e2ee_init())
        return false;
    unsigned long long mac_len = 0;
    static const uint8_t empty = 0;
    int rc = crypto_aead_chacha20poly1305_ietf_encrypt_detached(
        ct ? ct : (uint8_t *)&mac_len,
        tag, &mac_len,
        pt ? pt : &empty, (unsigned long long)pt_len,
        aad ? aad : &empty, (unsigned long long)aad_len,
        NULL, nonce, key);
    return rc == 0 && mac_len == E2EE_TAG_LEN;
}

bool e2ee_chacha20_poly1305_decrypt(const uint8_t key[E2EE_KEY_LEN],
                                    const uint8_t nonce[E2EE_NONCE_LEN],
                                    const uint8_t *aad, size_t aad_len,
                                    const uint8_t *ct, size_t ct_len,
                                    const uint8_t tag[E2EE_TAG_LEN],
                                    uint8_t *pt)
{
    if (!key || !nonce || !tag || (ct_len > 0 && (!ct || !pt)) ||
        (aad_len > 0 && !aad) || !e2ee_init())
        return false;
    static const uint8_t empty = 0;
    uint8_t scratch = 0;
    return crypto_aead_chacha20poly1305_ietf_decrypt_detached(
               pt ? pt : &scratch, NULL,
               ct ? ct : &empty, (unsigned long long)ct_len,
               tag,
               aad ? aad : &empty, (unsigned long long)aad_len,
               nonce, key) == 0;
}

static const char B64[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

size_t e2ee_base64_encode(const uint8_t *in, size_t len, char *out, size_t out_size)
{
    if (!out || out_size == 0)
        return 0;
    out[0] = '\0';
    if (!in && len > 0)
        return 0;
    if (len > (SIZE_MAX - 2) / 4)
        return 0;
    size_t needed = ((len + 2) / 3) * 4 + 1;
    if (needed > out_size)
        return 0;
    size_t j = 0;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = ((uint32_t)in[i]) << 16;
        if (i + 1 < len)
            v |= ((uint32_t)in[i + 1]) << 8;
        if (i + 2 < len)
            v |= (uint32_t)in[i + 2];
        out[j++] = B64[(v >> 18) & 0x3F];
        out[j++] = B64[(v >> 12) & 0x3F];
        out[j++] = (i + 1 < len) ? B64[(v >> 6) & 0x3F] : '=';
        out[j++] = (i + 2 < len) ? B64[v & 0x3F] : '=';
    }
    out[j] = '\0';
    return j;
}

static int b64_val(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

int e2ee_base64_decode(const char *in, uint8_t *out, size_t out_size)
{
    if (!in || !out)
        return -1;
    size_t len = strlen(in);
    if (len == 0)
        return 0;
    if ((len & 3U) != 0)
        return -1;
    size_t j = 0;
    for (size_t i = 0; i < len; i += 4) {
        int v[4], pad = 0;
        for (int k = 0; k < 4; ++k) {
            char c = in[i + (size_t)k];
            if (c == '=') {
                if (k < 2)
                    return -1;
                v[k] = 0;
                pad++;
            } else {
                if (pad > 0)
                    return -1;
                v[k] = b64_val((unsigned char)c);
                if (v[k] < 0)
                    return -1;
            }
        }
        if (pad > 0 && i + 4 != len)
            return -1;
        uint32_t n = ((uint32_t)v[0] << 18) | ((uint32_t)v[1] << 12) |
                     ((uint32_t)v[2] << 6) | (uint32_t)v[3];
        if (j >= out_size) return -1;
        out[j++] = (uint8_t)((n >> 16) & 0xFF);
        if (pad < 2) {
            if (j >= out_size) return -1;
            out[j++] = (uint8_t)((n >> 8) & 0xFF);
        } else if (v[1] & 0x0F) {
            return -1;
        }
        if (pad < 1) {
            if (j >= out_size) return -1;
            out[j++] = (uint8_t)(n & 0xFF);
        } else if (pad == 1 && (v[2] & 0x03)) {
            return -1;
        }
    }
    if (j > (size_t)INT_MAX)
        return -1;
    return (int)j;
}

bool e2ee_encrypt_text(const uint8_t key[E2EE_KEY_LEN],
                       const char *plaintext,
                       char *nonce_b64, size_t nonce_b64_size,
                       char *ct_b64, size_t ct_b64_size)
{
    if (!key || !plaintext || !nonce_b64 || !ct_b64)
        return false;
    uint8_t nonce[E2EE_NONCE_LEN];
    if (!e2ee_random_bytes(nonce, E2EE_NONCE_LEN))
        return false;
    size_t pt_len = strlen(plaintext);
    if (pt_len > SIZE_MAX - E2EE_TAG_LEN)
        return false;
    size_t buf_len = pt_len + E2EE_TAG_LEN;
    uint8_t *buf = malloc(buf_len);
    if (!buf)
        return false;
    bool ok = e2ee_chacha20_poly1305_encrypt(key, nonce, NULL, 0,
                                             (const uint8_t *)plaintext, pt_len,
                                             buf, buf + pt_len);
    if (ok) {
        ok = e2ee_base64_encode(nonce, E2EE_NONCE_LEN, nonce_b64, nonce_b64_size) > 0 &&
             e2ee_base64_encode(buf, buf_len, ct_b64, ct_b64_size) > 0;
    }
    e2ee_secure_zero(buf, buf_len);
    free(buf);
    e2ee_secure_zero(nonce, sizeof(nonce));
    if (!ok) {
        if (nonce_b64_size > 0) nonce_b64[0] = '\0';
        if (ct_b64_size > 0) ct_b64[0] = '\0';
    }
    return ok;
}

bool e2ee_decrypt_text(const uint8_t key[E2EE_KEY_LEN],
                       const char *nonce_b64,
                       const char *ct_b64,
                       char *out, size_t out_size)
{
    if (!key || !nonce_b64 || !ct_b64 || !out || out_size == 0)
        return false;
    out[0] = '\0';
    uint8_t nonce[E2EE_NONCE_LEN + 4];
    int nlen = e2ee_base64_decode(nonce_b64, nonce, sizeof(nonce));
    if (nlen != E2EE_NONCE_LEN)
        return false;
    size_t max_ct = strlen(ct_b64);
    if (max_ct > 16U * 1024U * 1024U)
        return false;
    size_t buf_cap = (max_ct / 4) * 3 + 4;
    uint8_t *buf = malloc(buf_cap);
    if (!buf)
        return false;
    int clen = e2ee_base64_decode(ct_b64, buf, buf_cap);
    if (clen < E2EE_TAG_LEN) {
        e2ee_secure_zero(buf, buf_cap);
        free(buf);
        return false;
    }
    size_t pt_len = (size_t)(clen - E2EE_TAG_LEN);
    if (pt_len + 1 > out_size) {
        e2ee_secure_zero(buf, (size_t)clen);
        free(buf);
        return false;
    }
    bool ok = e2ee_chacha20_poly1305_decrypt(key, nonce, NULL, 0,
                                             buf, pt_len, buf + pt_len,
                                             (uint8_t *)out);
    e2ee_secure_zero(buf, (size_t)clen);
    free(buf);
    if (!ok) {
        out[0] = '\0';
        return false;
    }
    out[pt_len] = '\0';
    return true;
}

bool e2ee_noise_init(E2EENoiseSession *session, bool initiator,
                     const uint8_t local_priv[E2EE_KEY_LEN],
                     const uint8_t *prologue, size_t prologue_len)
{
    if (!session || !local_priv || !e2ee_init())
        return false;
    memset(session, 0, sizeof(*session));
    session->initiator = initiator;

    NoiseHandshakeState *hs = NULL;
    int role = initiator ? NOISE_ROLE_INITIATOR : NOISE_ROLE_RESPONDER;
    if (noise_handshakestate_new_by_name(&hs, E2EE_NOISE_PROTOCOL_NAME, role) !=
            NOISE_ERROR_NONE ||
        !hs) {
        session->failed = true;
        return false;
    }

    if (prologue && prologue_len > 0) {
        if (prologue_len > 1024 ||
            noise_handshakestate_set_prologue(hs, prologue, prologue_len) !=
                NOISE_ERROR_NONE) {
            noise_handshakestate_free(hs);
            session->failed = true;
            return false;
        }
    }

    NoiseDHState *dh = noise_handshakestate_get_local_keypair_dh(hs);
    if (!dh ||
        noise_dhstate_set_keypair_private(dh, local_priv, E2EE_KEY_LEN) !=
            NOISE_ERROR_NONE) {
        noise_handshakestate_free(hs);
        session->failed = true;
        return false;
    }

    if (noise_handshakestate_start(hs) != NOISE_ERROR_NONE) {
        noise_handshakestate_free(hs);
        session->failed = true;
        return false;
    }

    session->handshake = hs;
    return true;
}

void e2ee_noise_free(E2EENoiseSession *session)
{
    if (!session)
        return;
    if (session->handshake)
        noise_handshakestate_free((NoiseHandshakeState *)session->handshake);
    if (session->send_cipher)
        noise_cipherstate_free((NoiseCipherState *)session->send_cipher);
    if (session->recv_cipher)
        noise_cipherstate_free((NoiseCipherState *)session->recv_cipher);
    e2ee_secure_zero(session, sizeof(*session));
}

E2EENoiseAction e2ee_noise_action(const E2EENoiseSession *session)
{
    if (!session || session->failed)
        return E2EE_NOISE_FAILED;
    if (session->ready)
        return E2EE_NOISE_READY;
    if (!session->handshake)
        return E2EE_NOISE_FAILED;
    int act = noise_handshakestate_get_action(
        (const NoiseHandshakeState *)session->handshake);
    if (act == NOISE_ACTION_WRITE_MESSAGE)
        return E2EE_NOISE_WRITE;
    if (act == NOISE_ACTION_READ_MESSAGE)
        return E2EE_NOISE_READ;
    if (act == NOISE_ACTION_SPLIT)
        return E2EE_NOISE_SPLIT;
    return E2EE_NOISE_FAILED;
}

bool e2ee_noise_write_msg(E2EENoiseSession *session,
                          const uint8_t *payload, size_t payload_len,
                          uint8_t *out, size_t out_cap, size_t *out_len)
{
    if (!session || session->failed || session->ready || !session->handshake ||
        !out || !out_len || (payload_len > 0 && !payload) ||
        out_cap == 0 || out_cap > E2EE_NOISE_MAX_MSG) {
        if (session) session->failed = true;
        return false;
    }
    *out_len = 0;
    NoiseHandshakeState *hs = (NoiseHandshakeState *)session->handshake;
    if (noise_handshakestate_get_action(hs) != NOISE_ACTION_WRITE_MESSAGE) {
        session->failed = true;
        return false;
    }
    NoiseBuffer mbuf;
    NoiseBuffer pbuf;
    noise_buffer_set_output(mbuf, out, out_cap);
    if (payload && payload_len > 0)
        noise_buffer_set_input(pbuf, (uint8_t *)payload, payload_len);
    int err = noise_handshakestate_write_message(
        hs, &mbuf, (payload && payload_len > 0) ? &pbuf : NULL);
    if (err != NOISE_ERROR_NONE) {
        e2ee_secure_zero(out, out_cap);
        session->failed = true;
        return false;
    }
    *out_len = mbuf.size;
    return true;
}

bool e2ee_noise_read_msg(E2EENoiseSession *session,
                         const uint8_t *msg, size_t msg_len,
                         uint8_t *out_payload, size_t out_cap,
                         size_t *out_payload_len)
{
    if (!session || session->failed || session->ready || !session->handshake ||
        !msg || msg_len == 0 || msg_len > E2EE_NOISE_MAX_MSG) {
        if (session) session->failed = true;
        return false;
    }
    if (out_payload_len)
        *out_payload_len = 0;
    NoiseHandshakeState *hs = (NoiseHandshakeState *)session->handshake;
    if (noise_handshakestate_get_action(hs) != NOISE_ACTION_READ_MESSAGE) {
        session->failed = true;
        return false;
    }
    uint8_t *tmp = malloc(msg_len);
    if (!tmp) {
        session->failed = true;
        return false;
    }
    memcpy(tmp, msg, msg_len);
    NoiseBuffer mbuf;
    NoiseBuffer pbuf;
    noise_buffer_set_input(mbuf, tmp, msg_len);
    uint8_t scratch = 0;
    if (out_payload && out_cap > 0)
        noise_buffer_set_output(pbuf, out_payload, out_cap);
    else
        noise_buffer_set_output(pbuf, &scratch, 0);
    int err = noise_handshakestate_read_message(hs, &mbuf, &pbuf);
    e2ee_secure_zero(tmp, msg_len);
    free(tmp);
    if (err != NOISE_ERROR_NONE) {
        if (out_payload && out_cap > 0)
            e2ee_secure_zero(out_payload, out_cap);
        session->failed = true;
        return false;
    }
    if (out_payload_len)
        *out_payload_len = pbuf.size;
    return true;
}

bool e2ee_noise_split(E2EENoiseSession *session)
{
    if (!session || session->failed || session->ready || !session->handshake)
        return false;
    NoiseHandshakeState *hs = (NoiseHandshakeState *)session->handshake;
    if (noise_handshakestate_get_action(hs) != NOISE_ACTION_SPLIT) {
        session->failed = true;
        return false;
    }
    NoiseDHState *remote = noise_handshakestate_get_remote_public_key_dh(hs);
    if (!remote || !noise_dhstate_has_public_key(remote) ||
        noise_dhstate_get_public_key(remote, session->remote_pub, E2EE_KEY_LEN) !=
            NOISE_ERROR_NONE ||
        sodium_is_zero(session->remote_pub, E2EE_KEY_LEN) != 0) {
        session->failed = true;
        return false;
    }
    session->has_remote_pub = true;

    if (noise_handshakestate_get_handshake_hash(
            hs, session->handshake_hash, E2EE_NOISE_HASH_LEN) != NOISE_ERROR_NONE) {
        session->failed = true;
        return false;
    }

    NoiseCipherState *send_cs = NULL;
    NoiseCipherState *recv_cs = NULL;
    if (noise_handshakestate_split(hs, &send_cs, &recv_cs) != NOISE_ERROR_NONE ||
        !send_cs || !recv_cs) {
        if (send_cs) noise_cipherstate_free(send_cs);
        if (recv_cs) noise_cipherstate_free(recv_cs);
        session->failed = true;
        return false;
    }
    noise_handshakestate_free(hs);
    session->handshake = NULL;
    session->send_cipher = send_cs;
    session->recv_cipher = recv_cs;
    session->ready = true;
    session->send_count = 0;
    session->recv_count = 0;
    return true;
}

bool e2ee_noise_encrypt(E2EENoiseSession *session,
                        const uint8_t *pt, size_t pt_len,
                        uint8_t *out, size_t out_cap, size_t *out_len)
{
    if (!session || !session->ready || session->failed || !session->send_cipher ||
        !out || !out_len || (pt_len > 0 && !pt))
        return false;
    if (pt_len > SIZE_MAX - E2EE_TAG_LEN || pt_len + E2EE_TAG_LEN > out_cap ||
        session->send_count >= E2EE_NOISE_MAX_MSGS) {
        session->failed = true;
        return false;
    }
    if (pt_len > 0)
        memcpy(out, pt, pt_len);
    NoiseBuffer buf;
    noise_buffer_set_inout(buf, out, pt_len, out_cap);
    int err = noise_cipherstate_encrypt(
        (NoiseCipherState *)session->send_cipher, &buf);
    if (err != NOISE_ERROR_NONE) {
        e2ee_secure_zero(out, out_cap);
        session->failed = true;
        return false;
    }
    session->send_count++;
    *out_len = buf.size;
    return true;
}

bool e2ee_noise_decrypt(E2EENoiseSession *session,
                        const uint8_t *ct, size_t ct_len,
                        uint8_t *out, size_t out_cap, size_t *out_len)
{
    if (!session || !session->ready || session->failed || !session->recv_cipher ||
        !ct || ct_len < E2EE_TAG_LEN || !out || !out_len)
        return false;
    if (session->recv_count >= E2EE_NOISE_MAX_MSGS) {
        session->failed = true;
        return false;
    }
    size_t pt_len = ct_len - E2EE_TAG_LEN;
    if (pt_len > out_cap)
        return false;
    if (ct_len > out_cap) {
        uint8_t *tmp = malloc(ct_len);
        if (!tmp)
            return false;
        memcpy(tmp, ct, ct_len);
        NoiseBuffer buf;
        noise_buffer_set_input(buf, tmp, ct_len);
        int err = noise_cipherstate_decrypt(
            (NoiseCipherState *)session->recv_cipher, &buf);
        if (err != NOISE_ERROR_NONE || buf.size > out_cap) {
            e2ee_secure_zero(tmp, ct_len);
            free(tmp);
            e2ee_secure_zero(out, out_cap);
            session->failed = true;
            return false;
        }
        if (buf.size > 0)
            memcpy(out, buf.data, buf.size);
        e2ee_secure_zero(tmp, ct_len);
        free(tmp);
        session->recv_count++;
        *out_len = buf.size;
        return true;
    }
    memcpy(out, ct, ct_len);
    NoiseBuffer buf;
    noise_buffer_set_input(buf, out, ct_len);
    int err = noise_cipherstate_decrypt(
        (NoiseCipherState *)session->recv_cipher, &buf);
    if (err != NOISE_ERROR_NONE) {
        e2ee_secure_zero(out, out_cap);
        session->failed = true;
        return false;
    }
    session->recv_count++;
    *out_len = buf.size;
    return true;
}

bool e2ee_noise_is_ready(const E2EENoiseSession *session)
{
    return session && session->ready && !session->failed &&
           session->send_cipher && session->recv_cipher;
}

bool e2ee_noise_needs_rekey(const E2EENoiseSession *session)
{
    if (!e2ee_noise_is_ready(session))
        return true;
    return session->send_count >= E2EE_NOISE_REKEY_WARN ||
           session->recv_count >= E2EE_NOISE_REKEY_WARN;
}

bool e2ee_noise_get_remote_pub(const E2EENoiseSession *session,
                               uint8_t out[E2EE_KEY_LEN])
{
    if (!session || !session->has_remote_pub || !out)
        return false;
    memcpy(out, session->remote_pub, E2EE_KEY_LEN);
    return true;
}

bool e2ee_noise_get_handshake_hash(const E2EENoiseSession *session,
                                   uint8_t out[E2EE_NOISE_HASH_LEN])
{
    if (!session || !session->ready || !out)
        return false;
    memcpy(out, session->handshake_hash, E2EE_NOISE_HASH_LEN);
    return true;
}

void e2ee_key_fingerprint(const uint8_t pub[E2EE_KEY_LEN],
                          char *out, size_t out_size)
{
    if (!out || out_size == 0)
        return;
    out[0] = '\0';
    if (!pub)
        return;
    uint8_t hash[32];
    e2ee_sha256(pub, E2EE_KEY_LEN, hash);
    if (out_size >= 17)
        sodium_bin2hex(out, out_size, hash, 8);
    e2ee_secure_zero(hash, sizeof(hash));
}
