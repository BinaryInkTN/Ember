#include "e2ee.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

static uint32_t load32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void store32_le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void store64_le(uint8_t *p, uint64_t v)
{
    store32_le(p, (uint32_t)(v & 0xFFFFFFFFu));
    store32_le(p + 4, (uint32_t)(v >> 32));
}

static uint32_t rotl32(uint32_t x, int n)
{
    return (x << n) | (x >> (32 - n));
}

static uint32_t rotr32(uint32_t x, int n)
{
    return (x >> n) | (x << (32 - n));
}

static int ct_memcmp(const uint8_t *a, const uint8_t *b, size_t n)
{
    uint8_t d = 0;
    for (size_t i = 0; i < n; ++i)
        d |= (uint8_t)(a[i] ^ b[i]);
    return d;
}

static void secure_zero(void *p, size_t n)
{
    volatile uint8_t *vp = (volatile uint8_t *)p;
    for (size_t i = 0; i < n; ++i)
        vp[i] = 0;
}

bool e2ee_random_bytes(uint8_t *out, size_t len)
{
    if (!out || len == 0)
        return false;
#ifdef _WIN32
    return BCryptGenRandom(NULL, out, (ULONG)len,
                           BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#else
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0)
        return false;
    size_t got = 0;
    while (got < len) {
        ssize_t n = read(fd, out + got, len - got);
        if (n <= 0) {
            close(fd);
            return false;
        }
        got += (size_t)n;
    }
    close(fd);
    return true;
#endif
}

typedef int64_t fe[16];

static const uint8_t X25519_BASE[32] = {9};

static void fe_unpack(fe o, const uint8_t n[32])
{
    for (int i = 0; i < 16; ++i)
        o[i] = (int64_t)n[2 * i] + ((int64_t)n[2 * i + 1] << 8);
    o[15] &= 0x7FFF;
}

static void fe_carry(fe o)
{
    for (int i = 0; i < 16; ++i) {
        int64_t c = o[i] >> 16;
        o[i] -= c * 65536;
        if (i < 15)
            o[i + 1] += c;
        else
            o[0] += c * 38;
    }
}

static void fe_pack(uint8_t o[32], const fe n)
{
    fe t, m;
    for (int i = 0; i < 16; ++i)
        t[i] = n[i];
    fe_carry(t);
    fe_carry(t);
    fe_carry(t);
    for (int j = 0; j < 2; ++j) {
        m[0] = t[0] - 0xFFED;
        for (int i = 1; i < 15; ++i) {
            m[i] = t[i] - 0xFFFF - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xFFFF;
        }
        m[15] = t[15] - 0x7FFF - ((m[14] >> 16) & 1);
        int64_t b = (m[15] >> 16) & 1;
        m[14] &= 0xFFFF;
        int64_t mask = b - 1;
        for (int i = 0; i < 16; ++i)
            t[i] ^= mask & (t[i] ^ m[i]);
    }
    for (int i = 0; i < 16; ++i) {
        o[2 * i] = (uint8_t)(t[i] & 0xFF);
        o[2 * i + 1] = (uint8_t)((t[i] >> 8) & 0xFF);
    }
}

static void fe_cswap(fe p, fe q, int b)
{
    int64_t mask = -((int64_t)b);
    for (int i = 0; i < 16; ++i) {
        int64_t t = mask & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

static void fe_add(fe o, const fe a, const fe b)
{
    for (int i = 0; i < 16; ++i)
        o[i] = a[i] + b[i];
}

static void fe_sub(fe o, const fe a, const fe b)
{
    for (int i = 0; i < 16; ++i)
        o[i] = a[i] - b[i];
}

static void fe_mul(fe o, const fe a, const fe b)
{
    int64_t t[31];
    memset(t, 0, sizeof(t));
    for (int i = 0; i < 16; ++i)
        for (int j = 0; j < 16; ++j)
            t[i + j] += a[i] * b[j];
    for (int i = 0; i < 15; ++i)
        t[i] += 38 * t[i + 16];
    for (int i = 0; i < 16; ++i)
        o[i] = t[i];
    fe_carry(o);
    fe_carry(o);
}

static void fe_sq(fe o, const fe a)
{
    fe_mul(o, a, a);
}

static void fe_inv(fe o, const fe i)
{
    fe c;
    for (int a = 0; a < 16; ++a)
        c[a] = i[a];
    for (int a = 253; a >= 0; --a) {
        fe_sq(c, c);
        if (a != 2 && a != 4)
            fe_mul(c, c, i);
    }
    for (int a = 0; a < 16; ++a)
        o[a] = c[a];
}

static void x25519_scalarmult(uint8_t out[32], const uint8_t scalar[32],
                              const uint8_t point[32])
{
    uint8_t z[32];
    memcpy(z, scalar, 32);
    z[0] &= 248;
    z[31] = (uint8_t)((z[31] & 127) | 64);

    fe x, a, b, c, d, e, f;
    memset(a, 0, sizeof(a));
    memset(b, 0, sizeof(b));
    memset(c, 0, sizeof(c));
    memset(d, 0, sizeof(d));
    fe_unpack(x, point);
    memcpy(b, x, sizeof(fe));
    a[0] = 1;
    d[0] = 1;

    static const fe a24 = {0xdb41, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

    for (int i = 254; i >= 0; --i) {
        int r = (z[i >> 3] >> (i & 7)) & 1;
        fe_cswap(a, b, r);
        fe_cswap(c, d, r);
        fe_add(e, a, c);
        fe_sub(a, a, c);
        fe_add(c, b, d);
        fe_sub(b, b, d);
        fe_sq(d, e);
        fe_sq(f, a);
        fe_mul(a, c, a);
        fe_mul(c, b, e);
        fe_add(e, a, c);
        fe_sub(a, a, c);
        fe_sq(b, a);
        fe_sub(c, d, f);
        fe_mul(a, c, a24);
        fe_add(a, a, d);
        fe_mul(c, c, a);
        fe_mul(a, d, f);
        fe_mul(d, b, x);
        fe_sq(b, e);
        fe_cswap(a, b, r);
        fe_cswap(c, d, r);
    }

    fe_inv(c, c);
    fe_mul(a, a, c);
    fe_pack(out, a);
    secure_zero(z, sizeof(z));
}

void e2ee_x25519_keypair(uint8_t priv[E2EE_KEY_LEN], uint8_t pub[E2EE_KEY_LEN])
{
    (void)e2ee_random_bytes(priv, E2EE_KEY_LEN);
    priv[0] &= 248;
    priv[31] = (uint8_t)((priv[31] & 127) | 64);
    x25519_scalarmult(pub, priv, X25519_BASE);
}

bool e2ee_x25519_shared(uint8_t out[E2EE_KEY_LEN],
                        const uint8_t priv[E2EE_KEY_LEN],
                        const uint8_t peer_pub[E2EE_KEY_LEN])
{
    if (!out || !priv || !peer_pub)
        return false;
    x25519_scalarmult(out, priv, peer_pub);
    uint8_t acc = 0;
    for (int i = 0; i < E2EE_KEY_LEN; ++i)
        acc |= out[i];
    return acc != 0;
}

typedef struct {
    uint32_t h[8];
    uint8_t buf[64];
    uint64_t total;
    size_t used;
} Sha256Ctx;

static void sha256_block(Sha256Ctx *ctx, const uint8_t b[64])
{
    static const uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
        0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
        0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
        0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
        0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
        0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
        0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
        0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
        0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };
    uint32_t w[64];
    for (int i = 0; i < 16; ++i)
        w[i] = ((uint32_t)b[4 * i] << 24) | ((uint32_t)b[4 * i + 1] << 16) |
               ((uint32_t)b[4 * i + 2] << 8) | (uint32_t)b[4 * i + 3];
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = ctx->h[0], bb = ctx->h[1], c = ctx->h[2], d = ctx->h[3];
    uint32_t e = ctx->h[4], f = ctx->h[5], g = ctx->h[6], h = ctx->h[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + k[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & bb) ^ (a & c) ^ (bb & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = bb; bb = a; a = t1 + t2;
    }
    ctx->h[0] += a; ctx->h[1] += bb; ctx->h[2] += c; ctx->h[3] += d;
    ctx->h[4] += e; ctx->h[5] += f; ctx->h[6] += g; ctx->h[7] += h;
}

static void sha256_init(Sha256Ctx *ctx)
{
    ctx->h[0] = 0x6a09e667u; ctx->h[1] = 0xbb67ae85u;
    ctx->h[2] = 0x3c6ef372u; ctx->h[3] = 0xa54ff53au;
    ctx->h[4] = 0x510e527fu; ctx->h[5] = 0x9b05688cu;
    ctx->h[6] = 0x1f83d9abu; ctx->h[7] = 0x5be0cd19u;
    ctx->total = 0;
    ctx->used = 0;
}

static void sha256_update(Sha256Ctx *ctx, const uint8_t *data, size_t len)
{
    ctx->total += (uint64_t)len;
    while (len > 0) {
        size_t take = 64 - ctx->used;
        if (take > len)
            take = len;
        memcpy(ctx->buf + ctx->used, data, take);
        ctx->used += take;
        data += take;
        len -= take;
        if (ctx->used == 64) {
            sha256_block(ctx, ctx->buf);
            ctx->used = 0;
        }
    }
}

static void sha256_final(Sha256Ctx *ctx, uint8_t out[32])
{
    uint64_t bits = ctx->total * 8ULL;
    uint8_t pad = 0x80;
    sha256_update(ctx, &pad, 1);
    pad = 0;
    while (ctx->used != 56)
        sha256_update(ctx, &pad, 1);
    uint8_t len_be[8];
    for (int i = 0; i < 8; ++i)
        len_be[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha256_update(ctx, len_be, 8);
    for (int i = 0; i < 8; ++i) {
        out[4 * i] = (uint8_t)(ctx->h[i] >> 24);
        out[4 * i + 1] = (uint8_t)(ctx->h[i] >> 16);
        out[4 * i + 2] = (uint8_t)(ctx->h[i] >> 8);
        out[4 * i + 3] = (uint8_t)ctx->h[i];
    }
}

void e2ee_sha256(const uint8_t *data, size_t len, uint8_t out[32])
{
    Sha256Ctx ctx;
    sha256_init(&ctx);
    if (data && len > 0)
        sha256_update(&ctx, data, len);
    sha256_final(&ctx, out);
}

void e2ee_hmac_sha256(const uint8_t *key, size_t key_len,
                      const uint8_t *data, size_t data_len,
                      uint8_t out[32])
{
    uint8_t kblock[64];
    memset(kblock, 0, sizeof(kblock));
    if (key_len > 64)
        e2ee_sha256(key, key_len, kblock);
    else if (key && key_len > 0)
        memcpy(kblock, key, key_len);

    uint8_t ipad[64], opad[64];
    for (int i = 0; i < 64; ++i) {
        ipad[i] = (uint8_t)(kblock[i] ^ 0x36);
        opad[i] = (uint8_t)(kblock[i] ^ 0x5c);
    }
    uint8_t inner[32];
    Sha256Ctx ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, ipad, 64);
    if (data && data_len > 0)
        sha256_update(&ctx, data, data_len);
    sha256_final(&ctx, inner);

    sha256_init(&ctx);
    sha256_update(&ctx, opad, 64);
    sha256_update(&ctx, inner, 32);
    sha256_final(&ctx, out);

    secure_zero(kblock, sizeof(kblock));
    secure_zero(ipad, sizeof(ipad));
    secure_zero(opad, sizeof(opad));
    secure_zero(inner, sizeof(inner));
}

void e2ee_hkdf_sha256(const uint8_t *ikm, size_t ikm_len,
                      const uint8_t *salt, size_t salt_len,
                      const uint8_t *info, size_t info_len,
                      uint8_t *out, size_t out_len)
{
    uint8_t zeros[32] = {0};
    uint8_t prk[32];
    if (!salt || salt_len == 0) {
        salt = zeros;
        salt_len = 32;
    }
    e2ee_hmac_sha256(salt, salt_len, ikm, ikm_len, prk);

    uint8_t t[32];
    size_t t_len = 0;
    size_t pos = 0;
    uint8_t counter = 1;
    while (pos < out_len) {
        size_t buf_len = t_len + info_len + 1;
        uint8_t *buf = malloc(buf_len);
        if (!buf)
            break;
        if (t_len > 0)
            memcpy(buf, t, t_len);
        if (info && info_len > 0)
            memcpy(buf + t_len, info, info_len);
        buf[t_len + info_len] = counter++;
        e2ee_hmac_sha256(prk, 32, buf, buf_len, t);
        secure_zero(buf, buf_len);
        free(buf);
        t_len = 32;
        size_t take = out_len - pos;
        if (take > 32)
            take = 32;
        memcpy(out + pos, t, take);
        pos += take;
    }
    secure_zero(prk, sizeof(prk));
    secure_zero(t, sizeof(t));
}

bool e2ee_derive_session_key(uint8_t key[E2EE_KEY_LEN],
                             const uint8_t my_priv[E2EE_KEY_LEN],
                             const uint8_t peer_pub[E2EE_KEY_LEN],
                             const char *context)
{
    uint8_t shared[E2EE_KEY_LEN];
    if (!e2ee_x25519_shared(shared, my_priv, peer_pub))
        return false;
    static const uint8_t salt[] = "ember-e2ee-v1";
    const char *info = context ? context : "dm";
    e2ee_hkdf_sha256(shared, E2EE_KEY_LEN, salt, sizeof(salt) - 1,
                     (const uint8_t *)info, strlen(info), key, E2EE_KEY_LEN);
    secure_zero(shared, sizeof(shared));
    return true;
}

#define QR(a, b, c, d)                                                         \
    do {                                                                       \
        a += b; d ^= a; d = rotl32(d, 16);                                     \
        c += d; b ^= c; b = rotl32(b, 12);                                     \
        a += b; d ^= a; d = rotl32(d, 8);                                      \
        c += d; b ^= c; b = rotl32(b, 7);                                      \
    } while (0)

static void chacha20_block(uint8_t out[64], const uint8_t key[32],
                           uint32_t counter, const uint8_t nonce[12])
{
    uint32_t s[16];
    s[0] = 0x61707865u; s[1] = 0x3320646eu;
    s[2] = 0x79622d32u; s[3] = 0x6b206574u;
    for (int i = 0; i < 8; ++i)
        s[4 + i] = load32_le(key + 4 * i);
    s[12] = counter;
    s[13] = load32_le(nonce);
    s[14] = load32_le(nonce + 4);
    s[15] = load32_le(nonce + 8);

    uint32_t x[16];
    memcpy(x, s, sizeof(x));
    for (int i = 0; i < 10; ++i) {
        QR(x[0], x[4], x[8], x[12]);
        QR(x[1], x[5], x[9], x[13]);
        QR(x[2], x[6], x[10], x[14]);
        QR(x[3], x[7], x[11], x[15]);
        QR(x[0], x[5], x[10], x[15]);
        QR(x[1], x[6], x[11], x[12]);
        QR(x[2], x[7], x[8], x[13]);
        QR(x[3], x[4], x[9], x[14]);
    }
    for (int i = 0; i < 16; ++i)
        store32_le(out + 4 * i, x[i] + s[i]);
}

static void chacha20_xor(const uint8_t key[32], uint32_t counter,
                         const uint8_t nonce[12], const uint8_t *in,
                         uint8_t *out, size_t len)
{
    uint8_t ks[64];
    size_t pos = 0;
    while (pos < len) {
        chacha20_block(ks, key, counter++, nonce);
        size_t take = len - pos;
        if (take > 64)
            take = 64;
        for (size_t i = 0; i < take; ++i)
            out[pos + i] = (uint8_t)(in[pos + i] ^ ks[i]);
        pos += take;
    }
    secure_zero(ks, sizeof(ks));
}

typedef struct {
    uint32_t r[5];
    uint32_t h[5];
    uint32_t pad[4];
    uint8_t buf[16];
    size_t used;
} Poly1305Ctx;

static void poly1305_init(Poly1305Ctx *st, const uint8_t key[32])
{
    st->r[0] = load32_le(key + 0) & 0x03ffffffu;
    st->r[1] = (load32_le(key + 3) >> 2) & 0x03ffff03u;
    st->r[2] = (load32_le(key + 6) >> 4) & 0x03ffc0ffu;
    st->r[3] = (load32_le(key + 9) >> 6) & 0x03f03fffu;
    st->r[4] = (load32_le(key + 12) >> 8) & 0x000fffffu;
    memset(st->h, 0, sizeof(st->h));
    for (int i = 0; i < 4; ++i)
        st->pad[i] = load32_le(key + 16 + 4 * i);
    st->used = 0;
}

static void poly1305_block(Poly1305Ctx *st, const uint8_t m[16], int final)
{
    uint32_t hibit = final ? 0u : (1u << 24);
    uint32_t r0 = st->r[0], r1 = st->r[1], r2 = st->r[2], r3 = st->r[3], r4 = st->r[4];
    uint32_t s1 = r1 * 5, s2 = r2 * 5, s3 = r3 * 5, s4 = r4 * 5;
    uint32_t h0 = st->h[0], h1 = st->h[1], h2 = st->h[2], h3 = st->h[3], h4 = st->h[4];

    h0 += load32_le(m + 0) & 0x03ffffffu;
    h1 += (load32_le(m + 3) >> 2) & 0x03ffffffu;
    h2 += (load32_le(m + 6) >> 4) & 0x03ffffffu;
    h3 += (load32_le(m + 9) >> 6) & 0x03ffffffu;
    h4 += (load32_le(m + 12) >> 8) | hibit;

    uint64_t d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * s4 + (uint64_t)h2 * s3 + (uint64_t)h3 * s2 + (uint64_t)h4 * s1;
    uint64_t d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * s4 + (uint64_t)h3 * s3 + (uint64_t)h4 * s2;
    uint64_t d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0 + (uint64_t)h3 * s4 + (uint64_t)h4 * s3;
    uint64_t d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1 + (uint64_t)h3 * r0 + (uint64_t)h4 * s4;
    uint64_t d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2 + (uint64_t)h3 * r1 + (uint64_t)h4 * r0;

    uint32_t c;
    c = (uint32_t)(d0 >> 26); h0 = (uint32_t)d0 & 0x03ffffffu; d1 += c;
    c = (uint32_t)(d1 >> 26); h1 = (uint32_t)d1 & 0x03ffffffu; d2 += c;
    c = (uint32_t)(d2 >> 26); h2 = (uint32_t)d2 & 0x03ffffffu; d3 += c;
    c = (uint32_t)(d3 >> 26); h3 = (uint32_t)d3 & 0x03ffffffu; d4 += c;
    c = (uint32_t)(d4 >> 26); h4 = (uint32_t)d4 & 0x03ffffffu; h0 += c * 5;
    c = h0 >> 26; h0 &= 0x03ffffffu; h1 += c;

    st->h[0] = h0; st->h[1] = h1; st->h[2] = h2; st->h[3] = h3; st->h[4] = h4;
}

static void poly1305_update(Poly1305Ctx *st, const uint8_t *m, size_t bytes)
{
    if (!m || bytes == 0)
        return;
    while (bytes > 0) {
        size_t take = 16 - st->used;
        if (take > bytes)
            take = bytes;
        memcpy(st->buf + st->used, m, take);
        st->used += take;
        m += take;
        bytes -= take;
        if (st->used == 16) {
            poly1305_block(st, st->buf, 0);
            st->used = 0;
        }
    }
}

static void poly1305_pad16(Poly1305Ctx *st, size_t len)
{
    static const uint8_t zeros[16] = {0};
    size_t rem = len % 16;
    if (rem != 0)
        poly1305_update(st, zeros, 16 - rem);
}

static void poly1305_final(Poly1305Ctx *st, uint8_t tag[16])
{
    if (st->used > 0) {
        st->buf[st->used++] = 1;
        while (st->used < 16)
            st->buf[st->used++] = 0;
        poly1305_block(st, st->buf, 1);
    }

    uint32_t h0 = st->h[0], h1 = st->h[1], h2 = st->h[2], h3 = st->h[3], h4 = st->h[4];
    uint32_t c;
    c = h1 >> 26; h1 &= 0x03ffffffu; h2 += c;
    c = h2 >> 26; h2 &= 0x03ffffffu; h3 += c;
    c = h3 >> 26; h3 &= 0x03ffffffu; h4 += c;
    c = h4 >> 26; h4 &= 0x03ffffffu; h0 += c * 5;
    c = h0 >> 26; h0 &= 0x03ffffffu; h1 += c;

    uint32_t g0 = h0 + 5; c = g0 >> 26; g0 &= 0x03ffffffu;
    uint32_t g1 = h1 + c; c = g1 >> 26; g1 &= 0x03ffffffu;
    uint32_t g2 = h2 + c; c = g2 >> 26; g2 &= 0x03ffffffu;
    uint32_t g3 = h3 + c; c = g3 >> 26; g3 &= 0x03ffffffu;
    uint32_t g4 = h4 + c - (1u << 26);

    uint32_t mask = (g4 >> 31) - 1u;
    h0 = (h0 & ~mask) | (g0 & mask);
    h1 = (h1 & ~mask) | (g1 & mask);
    h2 = (h2 & ~mask) | (g2 & mask);
    h3 = (h3 & ~mask) | (g3 & mask);
    h4 = (h4 & ~mask) | (g4 & mask);

    h0 = (h0) | (h1 << 26);
    h1 = (h1 >> 6) | (h2 << 20);
    h2 = (h2 >> 12) | (h3 << 14);
    h3 = (h3 >> 18) | (h4 << 8);

    uint64_t f;
    f = (uint64_t)h0 + st->pad[0]; h0 = (uint32_t)f;
    f = (uint64_t)h1 + st->pad[1] + (f >> 32); h1 = (uint32_t)f;
    f = (uint64_t)h2 + st->pad[2] + (f >> 32); h2 = (uint32_t)f;
    f = (uint64_t)h3 + st->pad[3] + (f >> 32); h3 = (uint32_t)f;

    store32_le(tag + 0, h0);
    store32_le(tag + 4, h1);
    store32_le(tag + 8, h2);
    store32_le(tag + 12, h3);
    secure_zero(st, sizeof(*st));
}

static void poly1305_mac(const uint8_t key[32], const uint8_t nonce[12],
                         const uint8_t *aad, size_t aad_len,
                         const uint8_t *ct, size_t ct_len,
                         uint8_t tag[16])
{
    uint8_t ot_key[64];
    chacha20_block(ot_key, key, 0, nonce);
    Poly1305Ctx st;
    poly1305_init(&st, ot_key);
    poly1305_update(&st, aad, aad_len);
    poly1305_pad16(&st, aad_len);
    poly1305_update(&st, ct, ct_len);
    poly1305_pad16(&st, ct_len);
    uint8_t lens[16];
    store64_le(lens, (uint64_t)aad_len);
    store64_le(lens + 8, (uint64_t)ct_len);
    poly1305_update(&st, lens, 16);
    poly1305_final(&st, tag);
    secure_zero(ot_key, sizeof(ot_key));
}

void e2ee_chacha20_poly1305_encrypt(const uint8_t key[E2EE_KEY_LEN],
                                    const uint8_t nonce[E2EE_NONCE_LEN],
                                    const uint8_t *aad, size_t aad_len,
                                    const uint8_t *pt, size_t pt_len,
                                    uint8_t *ct, uint8_t tag[E2EE_TAG_LEN])
{
    if (pt_len > 0)
        chacha20_xor(key, 1, nonce, pt, ct, pt_len);
    poly1305_mac(key, nonce, aad, aad_len, ct, pt_len, tag);
}

bool e2ee_chacha20_poly1305_decrypt(const uint8_t key[E2EE_KEY_LEN],
                                    const uint8_t nonce[E2EE_NONCE_LEN],
                                    const uint8_t *aad, size_t aad_len,
                                    const uint8_t *ct, size_t ct_len,
                                    const uint8_t tag[E2EE_TAG_LEN],
                                    uint8_t *pt)
{
    uint8_t expected[E2EE_TAG_LEN];
    poly1305_mac(key, nonce, aad, aad_len, ct, ct_len, expected);
    if (ct_memcmp(expected, tag, E2EE_TAG_LEN) != 0) {
        secure_zero(expected, sizeof(expected));
        return false;
    }
    secure_zero(expected, sizeof(expected));
    if (ct_len > 0)
        chacha20_xor(key, 1, nonce, ct, pt, ct_len);
    return true;
}

static const char B64[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

size_t e2ee_base64_encode(const uint8_t *in, size_t len, char *out, size_t out_size)
{
    if (!out || out_size == 0)
        return 0;
    size_t j = 0;
    for (size_t i = 0; i < len; i += 3) {
        if (j + 5 > out_size)
            break;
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
    size_t j = 0;
    for (size_t i = 0; i < len; ) {
        int v[4], pad = 0;
        for (int k = 0; k < 4; ++k) {
            if (i >= len)
                return -1;
            char c = in[i++];
            if (c == '=') {
                v[k] = 0;
                pad++;
            } else {
                v[k] = b64_val((unsigned char)c);
                if (v[k] < 0)
                    return -1;
            }
        }
        uint32_t n = ((uint32_t)v[0] << 18) | ((uint32_t)v[1] << 12) |
                     ((uint32_t)v[2] << 6) | (uint32_t)v[3];
        if (j >= out_size) return -1;
        out[j++] = (uint8_t)((n >> 16) & 0xFF);
        if (pad < 2) {
            if (j >= out_size) return -1;
            out[j++] = (uint8_t)((n >> 8) & 0xFF);
        }
        if (pad < 1) {
            if (j >= out_size) return -1;
            out[j++] = (uint8_t)(n & 0xFF);
        }
    }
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
    size_t buf_len = pt_len + E2EE_TAG_LEN;
    uint8_t *buf = malloc(buf_len);
    if (!buf)
        return false;
    e2ee_chacha20_poly1305_encrypt(key, nonce, NULL, 0,
                                   (const uint8_t *)plaintext, pt_len,
                                   buf, buf + pt_len);
    e2ee_base64_encode(nonce, E2EE_NONCE_LEN, nonce_b64, nonce_b64_size);
    e2ee_base64_encode(buf, buf_len, ct_b64, ct_b64_size);
    secure_zero(buf, buf_len);
    free(buf);
    return nonce_b64[0] != '\0' && ct_b64[0] != '\0';
}

bool e2ee_decrypt_text(const uint8_t key[E2EE_KEY_LEN],
                       const char *nonce_b64,
                       const char *ct_b64,
                       char *out, size_t out_size)
{
    if (!key || !nonce_b64 || !ct_b64 || !out || out_size == 0)
        return false;
    uint8_t nonce[E2EE_NONCE_LEN + 4];
    int nlen = e2ee_base64_decode(nonce_b64, nonce, sizeof(nonce));
    if (nlen != E2EE_NONCE_LEN)
        return false;
    size_t max_ct = strlen(ct_b64);
    uint8_t *buf = malloc(max_ct + 4);
    if (!buf)
        return false;
    int clen = e2ee_base64_decode(ct_b64, buf, max_ct + 4);
    if (clen < E2EE_TAG_LEN) {
        free(buf);
        return false;
    }
    size_t pt_len = (size_t)(clen - E2EE_TAG_LEN);
    if (pt_len + 1 > out_size) {
        free(buf);
        return false;
    }
    bool ok = e2ee_chacha20_poly1305_decrypt(key, nonce, NULL, 0,
                                             buf, pt_len, buf + pt_len,
                                             (uint8_t *)out);
    secure_zero(buf, (size_t)clen);
    free(buf);
    if (!ok) {
        out[0] = '\0';
        return false;
    }
    out[pt_len] = '\0';
    return true;
}
