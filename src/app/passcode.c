#include "app_state.h"
#include "e2ee.h"
#include <sodium.h>
#include <errno.h>


#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#include <stdint.h>
#else
#include <dlfcn.h>
#include <signal.h>
#ifndef __ANDROID__
#include <spawn.h>
#endif
#include <sys/wait.h>
#ifdef __ANDROID__
#include <stdint.h>
#endif
#endif
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef _WIN32
#ifndef O_BINARY
#define O_BINARY 0
#endif
#define EMBER_OPEN_BINARY O_BINARY
#else
#define EMBER_OPEN_BINARY 0
#endif

#define PIN_LEN 6
#define PIN_ROUNDS 200000
#define PIN_MAGIC_V2 "EAP2"
#define PIN_V2_SIZE 60
#define PIN_LEGACY_SIZE 48

static char s_pin[PIN_LEN + 1], s_first[PIN_LEN + 1];
static unsigned char s_salt[16], s_hash[32];
static bool s_hash_is_v2;
static uint32_t s_ops_limit = crypto_pwhash_OPSLIMIT_MODERATE;
static uint32_t s_mem_limit = crypto_pwhash_MEMLIMIT_MODERATE;
static bool s_setup;
static bool s_changing;
static int s_fails;
static time_t s_wait_until;
static AromaNode *s_lock_title, *s_lock_dots, *s_lock_note;

static void pin_put_u32_le(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v & 0xFFu);
    p[1] = (unsigned char)((v >> 8) & 0xFFu);
    p[2] = (unsigned char)((v >> 16) & 0xFFu);
    p[3] = (unsigned char)((v >> 24) & 0xFFu);
}

static uint32_t pin_get_u32_le(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool pin_write_all(int fd, const void *buf, size_t len)
{
    const unsigned char *p = (const unsigned char *)buf;
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        if (n == 0)
            return false;
        off += (size_t)n;
    }
    return true;
}

static void pin_state_path(char *out, size_t size);

static void pin_state_load(void)
{
    char path[720];
    pin_state_path(path, sizeof(path));
    int fd = open(path, O_RDONLY | EMBER_OPEN_BINARY);
    if (fd < 0)
        return;
    unsigned char buf[16];
    ssize_t n = read(fd, buf, sizeof(buf));
    close(fd);
    if (n != (ssize_t)sizeof(buf) || memcmp(buf, "EPS1", 4) != 0)
        return;
    s_fails = (int)pin_get_u32_le(buf + 4);
    if (s_fails < 0 || s_fails > 10000)
        s_fails = 5;
    uint64_t wait_u = (uint64_t)pin_get_u32_le(buf + 8) |
                      ((uint64_t)pin_get_u32_le(buf + 12) << 32);
    time_t now = time(NULL);
    time_t loaded_wait = (time_t)wait_u;
    if (loaded_wait > now + 3600)
        loaded_wait = now + 3600;
    if (loaded_wait < 0)
        loaded_wait = 0;
    s_wait_until = loaded_wait;
}

static void pin_state_save(void)
{
    char path[720], temp[740];
    pin_state_path(path, sizeof(path));
    snprintf(temp, sizeof(temp), "%s.tmp", path);
    unsigned char buf[16];
    memcpy(buf, "EPS1", 4);
    pin_put_u32_le(buf + 4, (uint32_t)(s_fails > 0 ? s_fails : 0));
    uint64_t wait_u = s_wait_until > 0 ? (uint64_t)s_wait_until : 0;
    pin_put_u32_le(buf + 8, (uint32_t)(wait_u & 0xFFFFFFFFu));
    pin_put_u32_le(buf + 12, (uint32_t)(wait_u >> 32));
    int fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC | EMBER_OPEN_BINARY, 0600);
    if (fd < 0)
        return;
    bool ok = pin_write_all(fd, buf, sizeof(buf));
#ifndef _WIN32
    if (ok)
        ok = fsync(fd) == 0;
#endif
    ok = close(fd) == 0 && ok;
#ifdef _WIN32
    ok = ok && MoveFileExA(temp, path, MOVEFILE_REPLACE_EXISTING) != 0;
#else
    ok = ok && rename(temp, path) == 0;
#endif
    if (!ok)
        unlink(temp);
}

static int pin_backoff_seconds(int fails)
{
    if (fails < 5) return 0;
    if (fails == 5) return 30;
    if (fails == 6) return 60;
    if (fails == 7) return 300;
    if (fails == 8) return 900;
    return 3600;
}

static void format_wait_msg(long secs, char *out, size_t out_size)
{
    if (secs < 0)
        secs = 0;
    if (secs >= 3600) {
        snprintf(out, out_size, "Too many tries. Wait %ldh %ldm",
                 secs / 3600, (secs % 3600) / 60);
    } else if (secs >= 60) {
        snprintf(out, out_size, "Too many tries. Wait %ldm %lds",
                 secs / 60, secs % 60);
    } else {
        snprintf(out, out_size, "Too many tries. Wait %lds", secs);
    }
}

static time_t s_last_wait_shown;

#if defined(__ANDROID__) || defined(_WIN32)

typedef struct {
    uint32_t h[8];
    uint64_t bits;
    unsigned char buf[64];
    size_t used;
} PinSha256;

static uint32_t pin_rotr(uint32_t x, int n)
{
    return (x >> n) | (x << (32 - n));
}

static void pin_sha256_block(PinSha256 *c, const unsigned char b[64])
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
        w[i] = ((uint32_t)b[i * 4] << 24) | ((uint32_t)b[i * 4 + 1] << 16) |
               ((uint32_t)b[i * 4 + 2] << 8) | (uint32_t)b[i * 4 + 3];
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = pin_rotr(w[i - 15], 7) ^ pin_rotr(w[i - 15], 18) ^
                      (w[i - 15] >> 3);
        uint32_t s1 = pin_rotr(w[i - 2], 17) ^ pin_rotr(w[i - 2], 19) ^
                      (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = c->h[0], b0 = c->h[1], c0 = c->h[2], d = c->h[3];
    uint32_t e = c->h[4], f = c->h[5], g = c->h[6], h = c->h[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t s1 = pin_rotr(e, 6) ^ pin_rotr(e, 11) ^ pin_rotr(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + s1 + ch + k[i] + w[i];
        uint32_t s0 = pin_rotr(a, 2) ^ pin_rotr(a, 13) ^ pin_rotr(a, 22);
        uint32_t maj = (a & b0) ^ (a & c0) ^ (b0 & c0);
        uint32_t t2 = s0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c0; c0 = b0; b0 = a; a = t1 + t2;
    }
    c->h[0] += a; c->h[1] += b0; c->h[2] += c0; c->h[3] += d;
    c->h[4] += e; c->h[5] += f; c->h[6] += g; c->h[7] += h;
}

static void pin_sha256_init(PinSha256 *c)
{
    static const uint32_t init[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };
    for (int i = 0; i < 8; ++i)
        c->h[i] = init[i];
    c->bits = 0;
    c->used = 0;
}

static void pin_sha256_update(PinSha256 *c, const void *data, size_t len)
{
    const unsigned char *p = data;
    c->bits += (uint64_t)len * 8u;
    while (len) {
        size_t take = 64 - c->used;
        if (take > len)
            take = len;
        memcpy(c->buf + c->used, p, take);
        c->used += take;
        p += take;
        len -= take;
        if (c->used == 64) {
            pin_sha256_block(c, c->buf);
            c->used = 0;
        }
    }
}

static void pin_sha256_final(PinSha256 *c, unsigned char out[32])
{
    uint64_t bits = c->bits;
    unsigned char pad[64];
    size_t pad_len = c->used < 56 ? 56 - c->used : 120 - c->used;
    memset(pad, 0, pad_len);
    pad[0] = 0x80;
    unsigned char lenbuf[8];
    for (int i = 0; i < 8; ++i)
        lenbuf[i] = (unsigned char)(bits >> (56 - i * 8));
    pin_sha256_update(c, pad, pad_len);
    pin_sha256_update(c, lenbuf, 8);
    for (int i = 0; i < 8; ++i) {
        out[i * 4] = (unsigned char)(c->h[i] >> 24);
        out[i * 4 + 1] = (unsigned char)(c->h[i] >> 16);
        out[i * 4 + 2] = (unsigned char)(c->h[i] >> 8);
        out[i * 4 + 3] = (unsigned char)c->h[i];
    }
}

static void pin_sha256(const void *data, size_t len, unsigned char out[32])
{
    PinSha256 c;
    pin_sha256_init(&c);
    pin_sha256_update(&c, data, len);
    pin_sha256_final(&c, out);
}

static void pin_hmac_sha256(const unsigned char *key, size_t key_len,
                            const unsigned char *data, size_t data_len,
                            unsigned char out[32])
{
    unsigned char k[64] = {0}, ipad[64], opad[64], inner[32];
    if (key_len > sizeof(k)) {
        pin_sha256(key, key_len, k);
    } else {
        memcpy(k, key, key_len);
    }
    for (size_t i = 0; i < sizeof(k); ++i) {
        ipad[i] = (unsigned char)(k[i] ^ 0x36);
        opad[i] = (unsigned char)(k[i] ^ 0x5c);
    }
    PinSha256 c;
    pin_sha256_init(&c);
    pin_sha256_update(&c, ipad, sizeof(ipad));
    pin_sha256_update(&c, data, data_len);
    pin_sha256_final(&c, inner);
    pin_sha256_init(&c);
    pin_sha256_update(&c, opad, sizeof(opad));
    pin_sha256_update(&c, inner, sizeof(inner));
    pin_sha256_final(&c, out);
}

static bool pin_pbkdf2(const char *pin, size_t pin_len,
                       const unsigned char *salt, size_t salt_len,
                       int rounds, unsigned char *out, size_t out_len)
{
    if (!pin || !salt || !out || rounds <= 0 || out_len == 0)
        return false;
    unsigned char sbuf[64];
    if (salt_len > sizeof(sbuf) - 4)
        return false;
    size_t pos = 0;
    uint32_t block = 1;
    while (pos < out_len) {
        memcpy(sbuf, salt, salt_len);
        sbuf[salt_len] = (unsigned char)(block >> 24);
        sbuf[salt_len + 1] = (unsigned char)(block >> 16);
        sbuf[salt_len + 2] = (unsigned char)(block >> 8);
        sbuf[salt_len + 3] = (unsigned char)block;
        unsigned char u[32], t[32];
        pin_hmac_sha256((const unsigned char *)pin, pin_len, sbuf,
                        salt_len + 4, u);
        memcpy(t, u, sizeof(t));
        for (int r = 1; r < rounds; ++r) {
            pin_hmac_sha256((const unsigned char *)pin, pin_len, u,
                            sizeof(u), u);
            for (size_t i = 0; i < sizeof(t); ++i)
                t[i] ^= u[i];
        }
        size_t take = out_len - pos < sizeof(t) ? out_len - pos : sizeof(t);
        memcpy(out + pos, t, take);
        pos += take;
        ++block;
    }
    return true;
}
#endif


static bool s_fp_offer;
static AromaNode *s_keys[12], *s_skip, *s_use_fp;


#define FP_TRIES 3
#if !defined(__ANDROID__) && !defined(_WIN32)
extern char **environ;
#endif
static pid_t s_fp_pid;
static int s_fp_fd = -1, s_fp_tries;
static bool s_fp_enabling;
static void lock_text(const char *title, const char *note);
static AromaNode *s_bio_key;
#ifdef __ANDROID__
#define FP_NAME "biometrics"
#define FP_MISSING "Set up biometrics in Android settings"
#define FP_TOUCH "Confirm it's you"
static atomic_int s_bio_result;
static bool s_bio_want, s_bio_waiting;


static void bio_result(bool success)
{
    atomic_store(&s_bio_result, success ? 1 : -1);
}

static bool bio_available(void)
{
    return aroma_android_biometric_available() == AROMA_BIO_AVAILABLE;
}
#elif defined(_WIN32)
#define FP_NAME "biometrics"
#define FP_MISSING "Fingerprint unlock is not available on Windows"
#define FP_TOUCH "Touch the sensor"
#else
#define FP_NAME "fingerprint"
#define FP_MISSING "Needs fprintd on this computer"
#define FP_TOUCH "Touch the sensor"
#endif
 void pin_path(char *out, size_t size);

static void fp_flag_path(char *out, size_t size)
{
    char pin[700];
    pin_path(pin, sizeof(pin));
    snprintf(out, size, "%s.fingerprint", pin);
}

 bool fp_enabled(void)
{
#ifdef __ANDROID__
    if (!bio_available()) return false;
#endif
    char path[720];
    fp_flag_path(path, sizeof(path));
    return access(path, F_OK) == 0;
}

 void fp_stop(void)
{
#ifndef _WIN32
    if (s_fp_pid > 0) {
        kill(s_fp_pid, SIGTERM);
        waitpid(s_fp_pid, NULL, 0);
    }
#endif
    if (s_fp_fd >= 0) close(s_fp_fd);
    s_fp_pid = 0;
    s_fp_fd = -1;
#ifdef __ANDROID__
    s_bio_want = s_bio_waiting = false;
    atomic_store(&s_bio_result, 0);
#endif
}


static bool fp_start(void)
{
#ifdef __ANDROID__
    fp_stop();
    if (!bio_available()) return false;
    s_bio_want = true;
    return true;
#elif defined(_WIN32)
    fp_stop();
    return false;
#else
    int out[2];
    fp_stop();
    if (pipe(out)) return false;
    fcntl(out[0], F_SETFL, O_NONBLOCK);
    fcntl(out[0], F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, out[1], 1);
    posix_spawn_file_actions_addclose(&actions, out[1]);
    char *argv[] = {"fprintd-verify", NULL};
    int failed = posix_spawnp(&s_fp_pid, argv[0], &actions, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    close(out[1]);
    if (failed) {
        close(out[0]);
        s_fp_pid = 0;
        return false;
    }
    s_fp_fd = out[0];
    return true;
#endif
}

static void fp_label(const char *text)
{
    if (s_fp_status) aroma_label_set_text(s_fp_status, text);
    aroma_ui_request_redraw(NULL);
}

 bool on_toggle_fingerprint(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    char path[720], pin[700];
    fp_flag_path(path, sizeof(path));
    pin_path(pin, sizeof(pin));
    if (access(pin, F_OK) != 0) {
        fp_label("Set a passcode first");
    } else if (fp_enabled()) {
        unlink(path);
        fp_label("Off");
    } else {
        s_fp_enabling = fp_start();
        fp_label(s_fp_enabling ? FP_TOUCH " to turn on"
                               : FP_MISSING);
    }
    return true;
}

static void skip_path(char *out, size_t size)
{
    char pin[700];
    pin_path(pin, sizeof(pin));
    snprintf(out, size, "%s.skip", pin);
}

static void pin_state_path(char *out, size_t size)
{
    char pin[700];
    pin_path(pin, sizeof(pin));
    snprintf(out, size, "%s.state", pin);
}


static void lock_layout(void)
{
    for (int i = 0; i < 12; ++i)
        if (s_keys[i]) aroma_node_set_hidden(s_keys[i], s_fp_offer);
    if (s_lock_dots) aroma_node_set_hidden(s_lock_dots, s_fp_offer);
    if (s_use_fp) aroma_node_set_hidden(s_use_fp, !s_fp_offer);
    if (s_bio_key)
        aroma_node_set_hidden(s_bio_key, s_fp_offer || s_setup || s_changing ||
                                             !fp_enabled());
    if (s_skip) aroma_node_set_hidden(s_skip, !s_setup && !s_fp_offer && !s_changing);
}

static void lock_finish(void)
{
    char path[700];
    pin_path(path, sizeof(path));
    if (s_pin_status)
        aroma_label_set_text(s_pin_status,
                             access(path, F_OK) == 0 ? "On" : "Off");
    if (s_pin_button)
        aroma_button_set_label(s_pin_button,
                               access(path, F_OK) == 0 ? "Change" : "Set up");
    fp_label(fp_enabled() ? "On" : "Off");
    fp_stop();
    if (s_skip) aroma_button_set_label(s_skip, "Skip");
    s_changing = false;
    s_fp_offer = s_fp_enabling = s_setup = s_locked = false;
    e2ee_secure_zero(s_pin, sizeof(s_pin));
    e2ee_secure_zero(s_first, sizeof(s_first));
    aroma_node_set_hidden(s_lock, true);
    aroma_ui_request_redraw(NULL);
}

static bool on_skip(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (!s_fp_offer && !s_changing) {
        char path[720];
        skip_path(path, sizeof(path));
        int fd = open(path, O_WRONLY | O_CREAT | EMBER_OPEN_BINARY, 0600);
        if (fd >= 0) close(fd);
    }
    lock_finish();
    return true;
}

static bool on_use_fingerprint(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    s_fp_enabling = fp_start();
    lock_text(NULL, s_fp_enabling ? FP_TOUCH : FP_MISSING);
    return true;
}


 void fp_poll(void)
{
#ifdef __ANDROID__
    if (s_bio_want) {
        s_bio_want = false;
        s_bio_waiting = true;
        atomic_store(&s_bio_result, 0);
        aroma_android_biometric_register(bio_result);
        aroma_android_biometric_authenticate(
            "Unlock Ember", s_fp_enabling ? "Turn on biometric unlock"
                                          : "Or cancel and enter your passcode");
        return;
    }
    int result = atomic_exchange(&s_bio_result, 0);
    if (!s_bio_waiting || !result) return;
    if (result < 0) {
        if (s_fp_enabling) fp_label("Not turned on");
        if (s_fp_offer) lock_text(NULL, "Not recognised. Try again or skip");
        else if (s_locked) lock_text(NULL, "Enter your passcode");
        aroma_ui_request_redraw(NULL);
        return;
    }
    s_bio_waiting = false;
    bool match = true;
#elif defined(_WIN32)
    bool match = false;
    (void)match;
    return;
#else
    int status = 0;
    if (s_fp_pid <= 0 || waitpid(s_fp_pid, &status, WNOHANG) != s_fp_pid)
        return;
    s_fp_pid = 0;
    char out[2048];
    ssize_t n = read(s_fp_fd, out, sizeof(out) - 1);
    out[n > 0 ? n : 0] = '\0';
    bool match = WIFEXITED(status) && WEXITSTATUS(status) == 0 &&
                 strstr(out, "verify-match") != NULL;
    fp_stop();
#endif
    if (s_fp_enabling) {
        s_fp_enabling = false;
        char path[720];
        fp_flag_path(path, sizeof(path));
        int fd = match ? open(path, O_WRONLY | O_CREAT | EMBER_OPEN_BINARY, 0600) : -1;
        if (fd >= 0) close(fd);
        fp_label(fd >= 0 ? "On" : "Not recognised. Enroll a finger first");
        if (s_fp_offer && fd >= 0)
            lock_finish();
        else if (s_fp_offer)
            lock_text(NULL, "Not recognised. Try again or skip");
        return;
    }
    if (!s_locked) return;
    if (match) {
        s_pin[0] = '\0';
        s_fails = 0;
        s_locked = false;
        aroma_node_set_hidden(s_lock, true);
    } else if (++s_fp_tries < FP_TRIES && fp_start()) {
        lock_text(NULL, "Try the sensor again, or use your passcode");
    } else {
        lock_text(NULL, "Enter your passcode");
    }
    aroma_ui_request_redraw(NULL);
}

static bool pin_hash_argon2id(const char *pin, const unsigned char *salt,
                              uint32_t ops, uint32_t mem, unsigned char *out)
{
    if (!pin || !salt || !out || !e2ee_init())
        return false;
    return crypto_pwhash(out, 32, pin, strlen(pin), salt,
                         (unsigned long long)ops, (size_t)mem,
                         crypto_pwhash_ALG_ARGON2ID13) == 0;
}

static bool pin_hash_legacy(const char *pin, const unsigned char *salt,
                            unsigned char *out)
{
#if defined(__ANDROID__) || defined(_WIN32)
    return pin_pbkdf2(pin, PIN_LEN, salt, 16, PIN_ROUNDS, out, 32);
#else
    static int (*kdf)(const char *, int, const unsigned char *, int, int,
                      const void *, int, unsigned char *);
    static const void *(*sha256)(void);
    if (!kdf) {
        void *lib = dlopen("libcrypto.so.3", RTLD_LAZY);
        if (!lib) lib = dlopen("libcrypto.so.1.1", RTLD_LAZY);
        if (!lib) return false;
        *(void **)&sha256 = dlsym(lib, "EVP_sha256");
        *(void **)&kdf = dlsym(lib, "PKCS5_PBKDF2_HMAC");
    }
    return kdf && sha256 &&
           kdf(pin, PIN_LEN, salt, 16, PIN_ROUNDS, sha256(), 32, out) == 1;
#endif
}

static bool pin_hash(const char *pin, const unsigned char *salt, unsigned char *out)
{
    if (s_hash_is_v2)
        return pin_hash_argon2id(pin, salt, s_ops_limit, s_mem_limit, out);
    return pin_hash_legacy(pin, salt, out);
}


 void pin_path(char *out, size_t size)
{
    const char *dir = getenv("AROMA_CHAT_DATA_DIR");
#ifdef _WIN32
    if (dir && *dir) {
        snprintf(out, size, "%s/passcode", dir);
        return;
    }
    const char *appdata = getenv("LOCALAPPDATA");
    const char *profile = getenv("USERPROFILE");
    const char *temp = getenv("TEMP");
    if (appdata && *appdata)
        snprintf(out, size, "%s/aroma_community_chat/passcode", appdata);
    else if (profile && *profile)
        snprintf(out, size, "%s/AppData/Local/aroma_community_chat/passcode",
                 profile);
    else if (temp && *temp)
        snprintf(out, size, "%s/aroma_community_chat/passcode", temp);
    else
        snprintf(out, size, "passcode");
#else
    const char *xdg = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
    if (dir && *dir)
        snprintf(out, size, "%s/passcode", dir);
    else if (xdg && *xdg)
        snprintf(out, size, "%s/aroma_community_chat/passcode", xdg);
    else if (home && *home)
        snprintf(out, size, "%s/.local/share/aroma_community_chat/passcode", home);
    else
        snprintf(out, size, "/tmp/aroma_community_chat_%ld/passcode", (long)getuid());
#endif
}

static bool pin_save(const char *pin)
{
    char path[700], temp[720];
    pin_path(path, sizeof(path));
    snprintf(temp, sizeof(temp), "%s.tmp", path);
    unsigned char new_salt[16], new_hash[32];
    uint32_t ops = (uint32_t)crypto_pwhash_OPSLIMIT_MODERATE;
    uint32_t mem = (uint32_t)crypto_pwhash_MEMLIMIT_MODERATE;
    if (!e2ee_random_bytes(new_salt, sizeof(new_salt)) ||
        !pin_hash_argon2id(pin, new_salt, ops, mem, new_hash)) {
        e2ee_secure_zero(new_salt, sizeof(new_salt));
        e2ee_secure_zero(new_hash, sizeof(new_hash));
        return false;
    }
    unsigned char rec[PIN_V2_SIZE];
    memcpy(rec, PIN_MAGIC_V2, 4);
    memcpy(rec + 4, new_salt, 16);
    pin_put_u32_le(rec + 20, ops);
    pin_put_u32_le(rec + 24, mem);
    memcpy(rec + 28, new_hash, 32);
    int fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC | EMBER_OPEN_BINARY, 0600);
    if (fd < 0) {
        e2ee_secure_zero(new_salt, sizeof(new_salt));
        e2ee_secure_zero(new_hash, sizeof(new_hash));
        e2ee_secure_zero(rec, sizeof(rec));
        return false;
    }
    bool ok = pin_write_all(fd, rec, sizeof(rec));
#ifndef _WIN32
    if (ok)
        ok = fsync(fd) == 0;
#endif
    ok = close(fd) == 0 && ok;
#ifdef _WIN32
    ok = ok && MoveFileExA(temp, path, MOVEFILE_REPLACE_EXISTING) != 0;
#else
    ok = ok && rename(temp, path) == 0;
#endif
    if (ok) {
        memcpy(s_salt, new_salt, sizeof(s_salt));
        memcpy(s_hash, new_hash, sizeof(s_hash));
        s_ops_limit = ops;
        s_mem_limit = mem;
        s_hash_is_v2 = true;
    } else {
        unlink(temp);
    }
    e2ee_secure_zero(new_salt, sizeof(new_salt));
    e2ee_secure_zero(new_hash, sizeof(new_hash));
    e2ee_secure_zero(rec, sizeof(rec));
    return ok;
}

static void lock_text(const char *title, const char *note)
{
    char dots[PIN_LEN * 2 + 1];
    for (int i = 0; i < PIN_LEN; ++i) {
        dots[i * 2] = i < (int)strlen(s_pin) ? '*' : '-';
        dots[i * 2 + 1] = ' ';
    }
    dots[PIN_LEN * 2] = '\0';
    if (title) aroma_label_set_text(s_lock_title, title);
    if (note) aroma_label_set_text(s_lock_note, note);
    aroma_label_set_text(s_lock_dots, dots);
    center_label_x(s_lock_title, g.screen_width / 2, g.title_font);
    center_label_x(s_lock_note, g.screen_width / 2, g.small_font);
    aroma_node_invalidate(s_lock);
    aroma_ui_request_redraw(NULL);
}


static struct {
    char pin[PIN_LEN + 1];
    unsigned char salt[16], hash[32];
    bool busy, ready, ok;
    atomic_bool done;
    pthread_t thread;
} s_job;

static void *pin_worker(void *arg)
{
    (void)arg;
    s_job.ok = pin_hash(s_job.pin, s_job.salt, s_job.hash);
    atomic_store(&s_job.done, true);
    return NULL;
}


static bool pin_job_start(const char *pin)
{
    memcpy(s_job.pin, pin, sizeof(s_job.pin));
    memcpy(s_job.salt, s_salt, sizeof(s_job.salt));
    atomic_store(&s_job.done, false);
    s_job.busy = pthread_create(&s_job.thread, NULL, pin_worker, NULL) == 0;
    return s_job.busy;
}


static bool pin_check(const char *pin)
{
    unsigned char hash[32];
    bool ok;
    if (s_job.ready) {
        ok = s_job.ok &&
             e2ee_ct_equal((const uint8_t *)pin, (const uint8_t *)s_job.pin,
                           PIN_LEN);
        memcpy(hash, s_job.hash, sizeof(hash));
    } else {
        ok = pin_hash(pin, s_salt, hash);
    }
    bool match = ok && e2ee_ct_equal(hash, s_hash, 32);
    e2ee_secure_zero(hash, sizeof(hash));
    if (match) {
        s_fails = 0;
        s_wait_until = 0;
        pin_state_save();
        /* Transparently migrate legacy PBKDF2 passcode to Argon2id. */
        if (!s_hash_is_v2)
            (void)pin_save(pin);
        return true;
    }
    s_fails++;
    int wait_s = pin_backoff_seconds(s_fails);
    if (wait_s > 0) {
        time_t now = time(NULL);
        s_wait_until = now + wait_s;
        s_last_wait_shown = now;
        char msg[64];
        format_wait_msg((long)wait_s, msg, sizeof(msg));
        lock_text(NULL, msg);
    } else {
        int left = 5 - s_fails;
        char msg[64];
        if (left == 1)
            snprintf(msg, sizeof(msg), "Wrong passcode · 1 try left");
        else
            snprintf(msg, sizeof(msg), "Wrong passcode · %d tries left", left);
        lock_text(NULL, msg);
    }
    pin_state_save();
    return false;
}

static void lock_submit(void)
{
    char pin[PIN_LEN + 1];
    memcpy(pin, s_pin, sizeof(pin));

    if (!s_job.ready && !s_setup &&
        pin_job_start(pin)) {
        lock_text(NULL, "Checking...");
        return;
    }
    s_pin[0] = '\0';
    if (s_changing && !s_setup) {
        bool ok = pin_check(pin);
        e2ee_secure_zero(pin, sizeof(pin));
        if (ok) {
            s_setup = true;
            lock_text("New passcode", "6 digits. It cannot be recovered");
        }
        return;
    }
    if (s_setup && !s_first[0]) {
        memcpy(s_first, pin, sizeof(pin));
        e2ee_secure_zero(pin, sizeof(pin));
        lock_text("Confirm passcode", "Enter the same 6 digits again");
        return;
    }
    if (s_setup) {
        bool same = e2ee_ct_equal((const uint8_t *)pin,
                                  (const uint8_t *)s_first, PIN_LEN);
        e2ee_secure_zero(s_first, sizeof(s_first));
        bool saved = same && pin_save(pin);
        e2ee_secure_zero(pin, sizeof(pin));
        if (!saved) {
            lock_text(s_changing ? "New passcode" : "Create a passcode",
                      same ? "Could not save. Try again"
                           : "Passcodes didn't match. Try again");
            return;
        }
        if (s_changing) {
            lock_finish();
            return;
        }
        s_setup = false;
        s_fails = 0;
        s_wait_until = 0;
        pin_state_save();
#ifdef __ANDROID__
        if (!bio_available()) {
            lock_finish();
            return;
        }
#endif
        s_fp_offer = true;
        lock_layout();
        lock_text("Add " FP_NAME "?", "Optional. Enroll it in system settings first");
        return;
    } else {
        bool ok = pin_check(pin);
        e2ee_secure_zero(pin, sizeof(pin));
        if (!ok)
            return;
    }
    s_fails = 0;
    s_wait_until = 0;
    pin_state_save();
    fp_stop();
    s_locked = false;
    aroma_node_set_hidden(s_lock, true);
    aroma_ui_request_redraw(NULL);
}


 void lock_key(char key)
{
    if (!s_locked || s_fp_offer || s_job.busy)
        return;
    time_t now = time(NULL);
    if (now < s_wait_until) {
        s_last_wait_shown = now;
        char msg[64];
        format_wait_msg((long)(s_wait_until - now), msg, sizeof(msg));
        lock_text(NULL, msg);
        return;
    }
    size_t n = strlen(s_pin);
    if (key >= '0' && key <= '9') {
        if (n >= PIN_LEN)
            return;
        s_pin[n] = key;
        s_pin[n + 1] = '\0';
    } else if (n) {
        s_pin[n - 1] = '\0';
    }
    lock_text(NULL, "");
    if (strlen(s_pin) == PIN_LEN) lock_submit();
}

static bool on_lock_key(AromaNode *node, void *user_data)
{
    (void)node;
    lock_key((char)(intptr_t)user_data);
    return true;
}


 void pin_poll(void)
{
    if (s_locked && s_wait_until > 0) {
        time_t now = time(NULL);
        if (now >= s_wait_until) {
            s_wait_until = 0;
            s_last_wait_shown = 0;
            lock_text(NULL, "");
        } else if (now != s_last_wait_shown) {
            s_last_wait_shown = now;
            char msg[64];
            format_wait_msg((long)(s_wait_until - now), msg, sizeof(msg));
            lock_text(NULL, msg);
        }
    }
    if (!s_job.busy || !atomic_load(&s_job.done))
        return;
    pthread_join(s_job.thread, NULL);
    s_job.busy = false;

    if (s_locked && !s_setup &&
        e2ee_ct_equal((const uint8_t *)s_pin, (const uint8_t *)s_job.pin,
                      PIN_LEN)) {
        s_job.ready = true;
        lock_submit();
        s_job.ready = false;
    }
    e2ee_secure_zero(s_job.pin, sizeof(s_job.pin));
    e2ee_secure_zero(s_job.hash, sizeof(s_job.hash));
}


 void lock_show(void)
{
    char path[700];
    pin_path(path, sizeof(path));
    FILE *f = fopen(path, "rb");

    s_setup = !f && access(path, F_OK) != 0;
    char skipped[720];
    skip_path(skipped, sizeof(skipped));
    if (s_setup && access(skipped, F_OK) == 0) {
        lock_finish();
        return;
    }
    s_hash_is_v2 = false;
    if (f) {
        unsigned char buf[PIN_V2_SIZE];
        size_t got = fread(buf, 1, sizeof(buf), f);
        fclose(f);
        if (got == PIN_V2_SIZE && memcmp(buf, PIN_MAGIC_V2, 4) == 0) {
            uint32_t ops = pin_get_u32_le(buf + 20);
            uint32_t mem = pin_get_u32_le(buf + 24);
            if (ops >= (uint32_t)crypto_pwhash_OPSLIMIT_INTERACTIVE &&
                ops <= 64u &&
                mem >= (uint32_t)crypto_pwhash_MEMLIMIT_INTERACTIVE &&
                mem <= 512u * 1024u * 1024u) {
                memcpy(s_salt, buf + 4, 16);
                s_ops_limit = ops;
                s_mem_limit = mem;
                memcpy(s_hash, buf + 28, 32);
                s_hash_is_v2 = true;
            } else {
                /* Reject tampered/downgraded Argon2id parameters. */
                e2ee_secure_zero(s_hash, sizeof(s_hash));
                s_hash_is_v2 = false;
            }
        } else if (got == PIN_LEGACY_SIZE) {
            memcpy(s_salt, buf, 16);
            memcpy(s_hash, buf + 16, 32);
            s_hash_is_v2 = false;
        } else {
            e2ee_secure_zero(s_hash, sizeof(s_hash));
        }
        e2ee_secure_zero(buf, sizeof(buf));
    }
    pin_state_load();
    e2ee_secure_zero(s_pin, sizeof(s_pin));
    e2ee_secure_zero(s_first, sizeof(s_first));
    s_locked = true;
    s_fp_offer = s_changing = false;
    aroma_button_set_label(s_skip, "Skip");
    aroma_node_set_hidden(s_lock, false);
    lock_layout();
    aroma_ui_set_focused_node(NULL);
    time_t now = time(NULL);
    if (!s_setup && now < s_wait_until) {
        s_last_wait_shown = now;
        char msg[64];
        format_wait_msg((long)(s_wait_until - now), msg, sizeof(msg));
        lock_text("Enter passcode", msg);
    } else {
        lock_text(s_setup ? "Create a passcode" : "Enter passcode",
                  s_setup ? "6 digits. It cannot be recovered" : "");
    }
    s_fp_enabling = false;
    s_fp_tries = 0;
    fp_stop();
    if (s_setup) {
        char flag[720];
        fp_flag_path(flag, sizeof(flag));
        unlink(flag);
        fp_label("Off");
    } else if (fp_enabled() && fp_start()) {
        #ifdef __ANDROID__
        lock_text(NULL, "Use biometrics or enter passcode");
#else
        lock_text(NULL, "Touch the sensor or enter passcode");
#endif
    }
}

#ifdef __ANDROID__
static bool on_bio_key(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (s_locked && !s_setup && !s_changing && fp_enabled()) fp_start();
    return true;
}
#endif


 bool lock_build(void)
{
    int cx = g.screen_width / 2, top = (g.screen_height - 464) / 2;
    s_lock = add_card(g.root, 0, 0, g.screen_width, g.screen_height + 100, COLOR_CANVAS, 0);
    if (!s_lock) return false;
    aroma_node_set_z_index(s_lock, 1000);
    s_lock_title = add_label(s_lock, "Create a passcode", cx, top,
                             LABEL_STYLE_LABEL_LARGE, g.title_font, COLOR_TEXT);
    s_lock_dots = add_label(s_lock, "- - - - - - ", cx, top + 40,
                            LABEL_STYLE_LABEL_LARGE, g.headline_font, COLOR_PRIMARY);
    s_lock_note = add_label(s_lock, "6 digits. It cannot be recovered", cx, top + 80,
                            LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
    AromaNode *labels[] = {s_lock_title, s_lock_dots, s_lock_note};
    AromaFont *fonts[] = {g.title_font, g.headline_font, g.small_font};
    for (int i = 0; i < 3; ++i) {
        if (!labels[i]) return false;
        aroma_node_set_z_index(labels[i], 1001);
        center_label_x(labels[i], cx, fonts[i]);
    }
    static const char *const keys[] = {"1", "2", "3", "4", "5", "6",
                                       "7", "8", "9", "", "0", "Del"};
    for (int i = 0; i < 12; ++i) {
        if (!keys[i][0]) continue;
        AromaNode *b = add_button(s_lock, keys[i], cx - 120 + i % 3 * 84,
                                  top + 120 + i / 3 * 72, 72, 60, on_lock_key,
                                  (void *)(intptr_t)keys[i][0], BUTTON_TYPE_TONAL);
        if (!b) return false;
        aroma_node_set_z_index(b, 1001);
        s_keys[i] = b;
    }
    s_use_fp = add_button(s_lock, "Use " FP_NAME, cx - 120, top + 140, 240, 52,
                          on_use_fingerprint, NULL, BUTTON_TYPE_TONAL);
    s_skip = add_button(s_lock, "Skip", cx - 120, top + 412, 240, 48, on_skip,
                        NULL, BUTTON_TYPE_TONAL);
    if (!s_use_fp || !s_skip) return false;
    aroma_node_set_z_index(s_use_fp, 1001);
    aroma_node_set_z_index(s_skip, 1001);
#ifdef __ANDROID__

    s_bio_key = add_button(s_lock, "Bio", cx - 120, top + 336, 72, 60,
                           on_bio_key, NULL, BUTTON_TYPE_TONAL);
    if (!s_bio_key) return false;
    aroma_node_set_z_index(s_bio_key, 1001);
#endif
    return true;
}
 bool on_set_passcode(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    char path[700], skipped[720];
    pin_path(path, sizeof(path));
    if (access(path, F_OK) == 0) {
        fp_stop();
        s_pin[0] = s_first[0] = '\0';
        s_setup = s_fp_offer = s_fp_enabling = false;
        s_changing = s_locked = true;
        aroma_button_set_label(s_skip, "Cancel");
        aroma_node_set_hidden(s_lock, false);
        lock_layout();
        aroma_ui_set_focused_node(NULL);
        lock_text("Current passcode", "");
        return true;
    }
    skip_path(skipped, sizeof(skipped));
    unlink(skipped);
    lock_show();
    return true;
}
bool passcode_handle_back(void)
{
    if (s_changing || s_setup || s_fp_offer) {
        on_skip(NULL, NULL);
        return true;
    }
    return false;
}
