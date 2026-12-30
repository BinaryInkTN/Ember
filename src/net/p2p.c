#define _POSIX_C_SOURCE 200809L

#include "p2p.h"
#include "nat.h"
#include "local_db.h"
#include "e2ee.h"
#include "vault.h"
#include "webrtc_engine.h"

#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#elif defined(_WIN32)
#include "win32_compat.h"
#include <dirent.h>
#else
#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

#if !defined(__EMSCRIPTEN__)
#include <sys/stat.h>
#include <unistd.h>
#endif

#define P2P_DISCOVERY_PORT 4318
#define P2P_TCP_PORT 4319
#define P2P_MAX_PEERS 64
#define P2P_MAX_CONNS 64
#define P2P_MAX_UNAUTH_CONNS 16
#define P2P_MAX_CONNS_PER_IP 8
#define P2P_MAX_CONNS_LOOPBACK 32
#define P2P_MAX_PENDING_SIGNALS 128
#define P2P_MAX_INCOMING_SIGNALS 256
#define P2P_LINE_LIMIT (2 * 1024 * 1024)
#define P2P_OUTBUF_LIMIT (8 * 1024 * 1024)
#define P2P_GLOBAL_MEM_LIMIT (64 * 1024 * 1024)
#define P2P_ACCEPT_BUDGET_PER_TICK 16
#define P2P_ACCEPT_WINDOW_SECS 10
#define P2P_MAX_ACCEPTS_PER_WINDOW 32
#define P2P_MAX_MSGS_PER_SEC 120
#define P2P_MAX_UNAUTH_MSGS_PER_SEC 10
#define P2P_CONNECT_TIMEOUT 20
#define P2P_HANDSHAKE_TIMEOUT 25
#define P2P_ONION_HANDSHAKE_TIMEOUT 120
#define P2P_NOISE_MAX_AGE_SECS 86400
#define P2P_RECV_BUDGET_PER_TICK 8
#define P2P_SIGNAL_LIMIT (1024 * 1024)
#define P2P_PEER_TIMEOUT 30
#define LEGACY_GUILD_ID 1
#define P2P_PROTOCOL_VERSION 1

typedef struct P2PPeer {
    bool used;
    char peer_id[64];
    int user_id;
    char display_name[64];
    char username[64];
    char email[128];
    char presence[16];
    char ip[64];
    int port;
    time_t last_seen;
    time_t last_reply_sent;
    time_t last_connect_attempt;
    bool online;
    bool direct_hint;
    int voice_channel_id;
    char voice_session_id[64];
    bool self_mute;
    bool self_deaf;
    bool video;
    bool announced_voice;
} P2PPeer;

typedef struct P2PConn {
    bool used;
    bool connecting;
    bool hello_sent;
    bool hello_received;
    bool initiated_by_us;
    int fd;
    char ip[64];
    int port;
    char peer_id[64];
    int user_id;
    char *inbuf;
    size_t inlen;
    size_t incap;
    size_t inscan;
    char *outbuf;
    size_t outlen;
    size_t outcap;
    size_t outoff;
    time_t last_activity;
    time_t opened_at, last_recv, last_ping;
    time_t msg_window_start;
    int msg_window_count;
    int grants[64];
    int grant_count;
    char host[80];
    bool e2ee_ready;
    bool noise_started;
    int noise_step;
    time_t noise_established_at;
    uint8_t e2ee_key[E2EE_KEY_LEN];
    E2EENoiseSession noise;
} P2PConn;

typedef struct P2PPendingSignal {
    bool used;
    int target_user_id;
    char target_peer_id[64];
    char *payload;
    time_t created_at;
} P2PPendingSignal;


static cJSON *g_store = NULL;
static cJSON *g_identity = NULL;
static bool blocked_user_id(int user_id);
static bool g_storage_ready = false;
static bool g_store_dirty = false;
static bool g_identity_dirty = false;
static bool g_e2ee_init = false;
static uint8_t g_e2ee_priv[E2EE_KEY_LEN];
static uint8_t g_e2ee_pub[E2EE_KEY_LEN];
static char g_e2ee_pub_b64[64];

static void ensure_e2ee_keypair(void);
static char g_data_dir[512];
static P2PBusyHook g_busy_hook = NULL;
static int g_event_flags = 0;

static char g_self_peer_id[64];
static int g_self_user_id = 0;
static char g_self_display_name[64];
static char g_self_username[64];
static char g_self_email[128];
static char g_self_about[160];
static char g_self_accent_color[16] = "#FFB68C";
static char g_self_presence[16] = "online";
static int g_self_voice_channel = 0;
static int g_ring_channel;
static bool g_ring_answered;
static char g_self_voice_session[64];
static bool g_self_voice_mute = false;
static bool g_self_voice_deaf = false;
static bool g_self_voice_video = false;


static P2PPeer g_peers[P2P_MAX_PEERS];
static P2PConn g_conns[P2P_MAX_CONNS];
static size_t g_total_conn_mem = 0;
static time_t g_accept_window_start = 0;
static int g_accept_window_count = 0;
static P2PPendingSignal g_pending_signals[P2P_MAX_PENDING_SIGNALS];
static char *g_incoming_signals[P2P_MAX_INCOMING_SIGNALS];
static int g_incoming_signal_head = 0;
static int g_incoming_signal_count = 0;
static int g_udp_fd = -1;
static int g_tcp_fd = -1;
static int g_tcp_port = 0;
static bool g_network_ready = false;
static time_t g_last_announce = 0;
static time_t g_last_cleanup = 0;
static char *g_voice_participants_cache = NULL;
static int g_last_typing_channel = 0;
static char g_last_typing_name[64];
static bool g_typing_pending = false;


static void p2p_log(const char *message)
{
    if (!message)
        return;
#if !defined(__EMSCRIPTEN__)
    fprintf(stderr, "[p2p] %s\n", message);
#endif
}

static uint64_t random_u64(void)
{
    static uint64_t state = 0;
    if (state == 0) {
#if defined(__EMSCRIPTEN__)
        state = (uint64_t)(emscripten_get_now() * 1000.0) ^
                (uint64_t)(uintptr_t)&state;
#else
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        state = ((uint64_t)ts.tv_sec << 32) ^ (uint64_t)ts.tv_nsec ^
                ((uint64_t)time(NULL) << 16) ^ (uint64_t)getpid() ^
                (uint64_t)(uintptr_t)&state;
#endif
        if (state == 0)
            state = 0x9E3779B97F4A7C15ULL;
    }
    state ^= state >> 12;
    state ^= state << 25;
    state ^= state >> 27;
    return state * 2685821657736338717ULL;
}

static int random_range(int low, int high)
{
    if (high <= low)
        return low;
    return low + (int)(random_u64() % (uint64_t)(high - low + 1));
}

static void random_hex(char *out, size_t out_size, int bytes)
{
    static const char hex[] = "0123456789abcdef";
    if (!out || out_size == 0)
        return;
    out[0] = '\0';
    if (bytes <= 0)
        return;
    if (bytes > 128)
        bytes = 128;
    uint8_t rnd[128];
    if (!e2ee_random_bytes(rnd, (size_t)bytes)) {
        p2p_log("CSPRNG failure while generating random hex");
        return;
    }
    size_t used = 0;
    for (int i = 0; i < bytes && used + 2 < out_size; ++i) {
        out[used++] = hex[rnd[i] >> 4];
        out[used++] = hex[rnd[i] & 0x0f];
    }
    out[used] = '\0';
    e2ee_secure_zero(rnd, sizeof(rnd));
}

static void now_iso(char *out, size_t out_size)
{
    if (!out || out_size == 0)
        return;
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        ts.tv_sec = time(NULL);
        ts.tv_nsec = 0;
    }
    time_t t = ts.tv_sec;
    struct tm tmv;
#if defined(_WIN32)
    struct tm *tmp = gmtime(&t);
    if (tmp)
        tmv = *tmp;
    else
        memset(&tmv, 0, sizeof(tmv));
#else
    if (!gmtime_r(&t, &tmv))
        memset(&tmv, 0, sizeof(tmv));
#endif
    char base[32];
    if (!strftime(base, sizeof(base), "%Y-%m-%dT%H:%M:%S", &tmv))
        base[0] = '\0';
    snprintf(out, out_size, "%s.%06ldZ", base, ts.tv_nsec / 1000L);
}

static void copy_text(char *out, size_t out_size, const char *text)
{
    if (!out || out_size == 0)
        return;
    if (!text)
        text = "";
    snprintf(out, out_size, "%s", text);
}


static void sanitize_filename(const char *input, char *out, size_t out_size)
{
    if (!out || out_size == 0)
        return;
    out[0] = '\0';
    if (!input)
        input = "";

    const char *base = input;
    for (const char *c = input; *c; ++c) {
        if (*c == '/' || *c == '\\')
            base = c + 1;
    }

    size_t used = 0;
    for (const unsigned char *p = (const unsigned char *)base;
         *p && used + 1 < out_size; ++p) {
        unsigned char c = *p;
        if (c < 0x20 || c == 0x7f)
            continue;
        if (strchr("<>:\"|?*", (int)c) != NULL)
            c = '_';
        out[used++] = (char)c;
    }
    while (used > 0 && (out[used - 1] == ' ' || out[used - 1] == '.'))
        --used;
    out[used] = '\0';
    if (used == 0)
        snprintf(out, out_size, "%s", "attachment");
}

static const char *jstr(const cJSON *obj, const char *key, const char *def)
{
    const cJSON *item = obj ? cJSON_GetObjectItemCaseSensitive(obj, key) : NULL;
    return cJSON_IsString(item) && item->valuestring ? item->valuestring : def;
}

static int json_int(const cJSON *obj, const char *key, int def)
{
    const cJSON *item = obj ? cJSON_GetObjectItemCaseSensitive(obj, key) : NULL;
    if (!cJSON_IsNumber(item))
        return def;
    if (item->valuedouble > 2147483647.0 || item->valuedouble < -2147483647.0)
        return def;
    return item->valueint;
}


static int json_int_signed(const cJSON *obj, const char *key)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsNumber(item) ? item->valueint : 0;
}

static bool jbool(const cJSON *obj, const char *key, bool def)
{
    const cJSON *item = obj ? cJSON_GetObjectItemCaseSensitive(obj, key) : NULL;
    if (!cJSON_IsBool(item))
        return def;
    return cJSON_IsTrue(item);
}

static void jset_str(cJSON *obj, const char *key, const char *value)
{
    if (!obj || !key)
        return;
    cJSON *old = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (old)
        cJSON_Delete(cJSON_DetachItemFromObjectCaseSensitive(obj, key));
    cJSON_AddStringToObject(obj, key, value ? value : "");
}

static void ensure_e2ee_keypair(void)
{
    if (g_e2ee_init)
        return;
    bool loaded = false;

    /* 1. Load static X25519 identity key from OS-protected vault. */
    if (g_data_dir[0] && vault_is_ready()) {
        uint8_t *priv_blob = NULL;
        size_t priv_len = 0;
        int rc = vault_load_private(g_data_dir, "identity.key",
                                    "identity:x25519:v1",
                                    &priv_blob, &priv_len);
        if (rc == 1 && priv_blob && priv_len == E2EE_KEY_LEN) {
            uint8_t derived_pub[E2EE_KEY_LEN];
            if (e2ee_x25519_public_from_private(derived_pub, priv_blob)) {
                memcpy(g_e2ee_priv, priv_blob, E2EE_KEY_LEN);
                memcpy(g_e2ee_pub, derived_pub, E2EE_KEY_LEN);
                e2ee_base64_encode(g_e2ee_pub, E2EE_KEY_LEN,
                                   g_e2ee_pub_b64, sizeof(g_e2ee_pub_b64));
                loaded = true;
            }
        }
        if (priv_blob) {
            e2ee_secure_zero(priv_blob, priv_len);
            free(priv_blob);
        }
    }

    /* 2. Migrate any legacy plaintext e2eePriv out of g_identity JSON. */
    if (!loaded && g_identity) {
        const char *priv_b64 = jstr(g_identity, "e2eePriv", "");
        if (priv_b64[0]) {
            uint8_t tmp_priv[E2EE_KEY_LEN + 4];
            if (e2ee_base64_decode(priv_b64, tmp_priv, sizeof(tmp_priv)) ==
                E2EE_KEY_LEN) {
                uint8_t derived_pub[E2EE_KEY_LEN];
                if (e2ee_x25519_public_from_private(derived_pub, tmp_priv)) {
                    memcpy(g_e2ee_priv, tmp_priv, E2EE_KEY_LEN);
                    memcpy(g_e2ee_pub, derived_pub, E2EE_KEY_LEN);
                    e2ee_base64_encode(g_e2ee_pub, E2EE_KEY_LEN,
                                       g_e2ee_pub_b64, sizeof(g_e2ee_pub_b64));
                    if (g_data_dir[0] && vault_is_ready()) {
                        (void)vault_save_private(g_data_dir, "identity.key",
                                                 g_e2ee_priv, E2EE_KEY_LEN,
                                                 "identity:x25519:v1");
                    }
                    loaded = true;
                }
            }
            e2ee_secure_zero(tmp_priv, sizeof(tmp_priv));
        }
    }

    /* Always scrub plaintext private key from g_identity JSON. */
    if (g_identity && cJSON_GetObjectItemCaseSensitive(g_identity, "e2eePriv")) {
        cJSON_DeleteItemFromObjectCaseSensitive(g_identity, "e2eePriv");
        g_identity_dirty = true;
    }

    /* 3. Generate a fresh static keypair if none existed (fail closed on RNG error). */
    if (!loaded) {
        if (!e2ee_x25519_keypair(g_e2ee_priv, g_e2ee_pub)) {
            p2p_log("FATAL: CSPRNG failure generating E2EE identity keypair");
            return;
        }
        e2ee_base64_encode(g_e2ee_pub, E2EE_KEY_LEN,
                           g_e2ee_pub_b64, sizeof(g_e2ee_pub_b64));
        if (g_data_dir[0] && vault_is_ready()) {
            if (vault_save_private(g_data_dir, "identity.key",
                                   g_e2ee_priv, E2EE_KEY_LEN,
                                   "identity:x25519:v1") != 1) {
                p2p_log("WARNING: failed to persist identity key in vault");
            }
        }
    }
    if (g_identity) {
        jset_str(g_identity, "e2eePub", g_e2ee_pub_b64);
        g_identity_dirty = true;
    }
    g_e2ee_init = true;
}

static void jset_int(cJSON *obj, const char *key, int value)
{
    if (!obj || !key)
        return;
    cJSON *old = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (old)
        cJSON_Delete(cJSON_DetachItemFromObjectCaseSensitive(obj, key));
    cJSON_AddNumberToObject(obj, key, value);
}

static void jset_bool(cJSON *obj, const char *key, bool value)
{
    if (!obj || !key)
        return;
    cJSON *old = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (old)
        cJSON_Delete(cJSON_DetachItemFromObjectCaseSensitive(obj, key));
    cJSON_AddBoolToObject(obj, key, value);
}

static cJSON *ensure_array(cJSON *obj, const char *key)
{
    if (!obj)
        return NULL;
    cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsArray(item))
        return item;
    if (item)
        cJSON_Delete(cJSON_DetachItemFromObjectCaseSensitive(obj, key));
    item = cJSON_CreateArray();
    if (item)
        cJSON_AddItemToObject(obj, key, item);
    return item;
}

static void set_error(P2PClient *client, const char *message)
{
    if (!client)
        return;
    copy_text(client->error, sizeof(client->error),
              message && message[0] ? message : "The local request failed.");
}

static void set_busy(bool busy)
{
    if (g_busy_hook)
        g_busy_hook(busy);
}


#if defined(__EMSCRIPTEN__)
EM_JS(int, aroma_p2p_web_load, (const char *key, char *out, int cap), {
    try {
        var v = window.localStorage.getItem(UTF8ToString(key));
        if (v === null)
            return 0;
        var len = lengthBytesUTF8(v) + 1;
        if (len > cap)
            return -len;
        stringToUTF8(v, out, cap);
        return len;
    } catch (e) {
        return 0;
    }
});
EM_JS(void, aroma_p2p_web_save, (const char *key, const char *value), {
    try {
        window.localStorage.setItem(UTF8ToString(key), UTF8ToString(value));
    } catch (e) {
    }
});
EM_JS(void, aroma_p2p_web_remove, (const char *key), {
    try {
        window.localStorage.removeItem(UTF8ToString(key));
    } catch (e) {
    }
});
#else
static bool mkdir_p(const char *path)
{
    if (!path || !path[0])
        return false;
    char temp[512];
    copy_text(temp, sizeof(temp), path);
    size_t len = strlen(temp);
#ifdef _WIN32
    while (len > 1 && (temp[len - 1] == '/' || temp[len - 1] == '\\'))
        temp[--len] = '\0';
    for (char *p = temp + 1; *p; ++p) {
        if (*p == '/' || *p == '\\') {
            char sep = *p;
            *p = '\0';
            if (!(strlen(temp) == 2 && temp[1] == ':') &&
                ember_mkdir(temp) != 0)
                return false;
            *p = sep;
        }
    }
    if (ember_mkdir(temp) != 0)
        return false;
#else
    while (len > 1 && temp[len - 1] == '/')
        temp[--len] = '\0';
    for (char *p = temp + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(temp, 0700) != 0 && errno != EEXIST)
                return false;
            *p = '/';
        }
    }
    if (mkdir(temp, 0700) != 0 && errno != EEXIST)
        return false;
#endif
    return true;
}

static char *read_whole_file(const char *path, size_t *out_len)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return NULL;
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return NULL;
    }
    long size = ftell(file);
    if (size < 0 || size > 32 * 1024 * 1024) {
        fclose(file);
        return NULL;
    }
    rewind(file);
    char *data = malloc((size_t)size + 1);
    if (!data) {
        fclose(file);
        return NULL;
    }
    size_t got = size > 0 ? fread(data, 1, (size_t)size, file) : 0;
    fclose(file);
    data[got] = '\0';
    if (out_len)
        *out_len = got;
    return data;
}

static bool write_whole_file(const char *path, const char *data, size_t len)
{
    char temp[600];
    snprintf(temp, sizeof(temp), "%s.tmp", path);
    FILE *file = fopen(temp, "wb");
    if (!file)
        return false;
    bool ok = len == 0 || fwrite(data, 1, len, file) == len;
#ifdef _WIN32
    if (fflush(file) != 0 || _commit(_fileno(file)) != 0)
        ok = false;
#else
    if (fflush(file) != 0 || fsync(fileno(file)) != 0)
        ok = false;
#endif
    if (fclose(file) != 0)
        ok = false;
    if (!ok) {
        remove(temp);
        return false;
    }
#ifdef _WIN32
    if (!ember_replace_file(temp, path)) {
        remove(temp);
        return false;
    }
#else
    if (rename(temp, path) != 0) {
        remove(temp);
        return false;
    }
#endif
    return true;
}
#endif

static void resolve_data_dir(void)
{
    if (g_data_dir[0])
        return;
    const char *env = getenv("AROMA_CHAT_DATA_DIR");
    if (!env || !*env)
        env = getenv("AROMA_P2P_DATA_DIR");
#if defined(__EMSCRIPTEN__)
    copy_text(g_data_dir, sizeof(g_data_dir), "web-local-storage");
    return;
#elif defined(_WIN32)
    if (env && *env) {
        copy_text(g_data_dir, sizeof(g_data_dir), env);
    } else {
        const char *appdata = getenv("LOCALAPPDATA");
        const char *profile = getenv("USERPROFILE");
        const char *temp = getenv("TEMP");
        if (appdata && *appdata)
            snprintf(g_data_dir, sizeof(g_data_dir),
                     "%s/aroma_community_chat", appdata);
        else if (profile && *profile)
            snprintf(g_data_dir, sizeof(g_data_dir),
                     "%s/AppData/Local/aroma_community_chat", profile);
        else if (temp && *temp)
            snprintf(g_data_dir, sizeof(g_data_dir),
                     "%s/aroma_community_chat", temp);
        else
            snprintf(g_data_dir, sizeof(g_data_dir), "aroma_community_chat");
    }
#else
    if (env && *env) {
        copy_text(g_data_dir, sizeof(g_data_dir), env);
    } else {
        const char *xdg = getenv("XDG_DATA_HOME");
        const char *home = getenv("HOME");
        if (xdg && *xdg)
            snprintf(g_data_dir, sizeof(g_data_dir),
                     "%s/aroma_community_chat", xdg);
        else if (home && *home)
            snprintf(g_data_dir, sizeof(g_data_dir),
                     "%s/.local/share/aroma_community_chat", home);
        else
            snprintf(g_data_dir, sizeof(g_data_dir),
                     "/tmp/aroma_community_chat_%ld", (long)getuid());
    }
#endif
#if !defined(__EMSCRIPTEN__)
    if (!mkdir_p(g_data_dir))
        p2p_log("Could not create the local data directory");
#ifdef _WIN32
    _putenv_s("AROMA_CHAT_DATA_DIR", g_data_dir);
#endif
#endif
}

static char *storage_load(const char *key, size_t *out_len)
{
    if (out_len)
        *out_len = 0;
#if defined(__EMSCRIPTEN__)
    char js_key[96];
    snprintf(js_key, sizeof(js_key), "aroma_community_chat_v1_%s", key);
    int cap = 256 * 1024;
    char *buf = malloc((size_t)cap);
    if (!buf)
        return NULL;
    int got = aroma_p2p_web_load(js_key, buf, cap);
    if (got < 0) {
        int needed = -got;
        char *grown = realloc(buf, (size_t)needed);
        if (!grown) {
            free(buf);
            return NULL;
        }
        buf = grown;
        cap = needed;
        got = aroma_p2p_web_load(js_key, buf, cap);
    }
    if (got <= 0) {
        free(buf);
        return NULL;
    }
    if (out_len)
        *out_len = (size_t)(got - 1);
    return buf;
#else
    char path[600];
    snprintf(path, sizeof(path), "%s/%s.json", g_data_dir, key);
    return read_whole_file(path, out_len);
#endif
}

static bool storage_save(const char *key, const char *data, size_t len)
{
    if (!data)
        return false;
#if defined(__EMSCRIPTEN__)
    char js_key[96];
    snprintf(js_key, sizeof(js_key), "aroma_community_chat_v1_%s", key);
    aroma_p2p_web_save(js_key, data);
    (void)len;
    return true;
#else
    char path[600];
    snprintf(path, sizeof(path), "%s/%s.json", g_data_dir, key);
    return write_whole_file(path, data, len);
#endif
}

#if !defined(__EMSCRIPTEN__)
static void writer_wait(void);
#endif

static bool save_store_now(void)
{
    if (!g_store)
        return false;
#if !defined(__EMSCRIPTEN__)
    writer_wait();
#endif
    char *text = cJSON_PrintUnformatted(g_store);
    if (!text)
        return false;
#if defined(__EMSCRIPTEN__)
    bool ok = storage_save("conversations", text, strlen(text));
#else
    /* Never silently fall back to plaintext JSON storage. */
    bool ok = local_db_available() && local_db_save_store(text, strlen(text));
#endif
    if (ok)
        g_store_dirty = false;
    else
        p2p_log("Could not save local conversations database");
    cJSON_free(text);
    return ok;
}


#define SAVE_DELAY_MS 500
#define SAVE_RETRY_MS 5000
static int64_t g_save_due;

static int64_t mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static bool save_store(void)
{
#if defined(__EMSCRIPTEN__)
    return save_store_now();
#else
    g_store_dirty = true;
    return true;
#endif
}

#if !defined(__EMSCRIPTEN__)

static pthread_t g_writer;
static pthread_mutex_t g_writer_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_writer_cond = PTHREAD_COND_INITIALIZER;
static char *g_writer_job;
static bool g_writer_running, g_writer_busy, g_writer_quit, g_writer_failed;

static void *writer_main(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&g_writer_lock);
    for (;;) {
        while (!g_writer_job && !g_writer_quit)
            pthread_cond_wait(&g_writer_cond, &g_writer_lock);
        if (!g_writer_job)
            break;
        char *text = g_writer_job;
        g_writer_job = NULL;
        g_writer_busy = true;
        pthread_mutex_unlock(&g_writer_lock);
        bool ok = local_db_save_store(text, strlen(text));
        cJSON_free(text);
        pthread_mutex_lock(&g_writer_lock);
        g_writer_busy = false;
        if (!ok)
            g_writer_failed = true;
        pthread_cond_broadcast(&g_writer_cond);
    }
    pthread_mutex_unlock(&g_writer_lock);
    return NULL;
}


static bool writer_submit(char *text)
{
    if (!g_writer_running) {
        g_writer_quit = false;
        if (pthread_create(&g_writer, NULL, writer_main, NULL))
            return false;
        g_writer_running = true;
    }
    pthread_mutex_lock(&g_writer_lock);
    cJSON_free(g_writer_job);
    g_writer_job = text;
    pthread_cond_broadcast(&g_writer_cond);
    pthread_mutex_unlock(&g_writer_lock);
    return true;
}

static void writer_wait(void)
{
    pthread_mutex_lock(&g_writer_lock);
    while (g_writer_job || g_writer_busy)
        pthread_cond_wait(&g_writer_cond, &g_writer_lock);
    pthread_mutex_unlock(&g_writer_lock);
}


static void writer_stop(void)
{
    if (!g_writer_running)
        return;
    pthread_mutex_lock(&g_writer_lock);
    g_writer_quit = true;
    pthread_cond_broadcast(&g_writer_cond);
    pthread_mutex_unlock(&g_writer_lock);
    pthread_join(g_writer, NULL);
    g_writer_running = false;
}

static bool writer_take_failure(void)
{
    pthread_mutex_lock(&g_writer_lock);
    bool failed = g_writer_failed;
    g_writer_failed = false;
    pthread_mutex_unlock(&g_writer_lock);
    return failed;
}


static bool save_store_async(void)
{
    if (!g_store || !local_db_available())
        return save_store_now();
    char *text = cJSON_PrintUnformatted(g_store);
    if (!text)
        return false;
    if (!writer_submit(text)) {
        cJSON_free(text);
        return save_store_now();
    }
    g_store_dirty = false;
    return true;
}
#endif

static void flush_store(void)
{
#if !defined(__EMSCRIPTEN__)
    if (writer_take_failure()) {
        p2p_log("Could not save local conversations database");
        g_store_dirty = true;
        g_save_due = mono_ms() + SAVE_RETRY_MS;
    }
#endif
    if (!g_store_dirty) {
        g_save_due = 0;
        return;
    }
    int64_t now = mono_ms();
    if (!g_save_due)
        g_save_due = now + SAVE_DELAY_MS;
    else if (now >= g_save_due)
#if defined(__EMSCRIPTEN__)
        g_save_due = save_store_now() ? 0 : now + SAVE_RETRY_MS;
#else
        g_save_due = save_store_async() ? 0 : now + SAVE_RETRY_MS;
#endif
}

static bool save_identity(void)
{
    if (!g_identity)
        return false;
    char *text = cJSON_PrintUnformatted(g_identity);
    if (!text)
        return false;
#if defined(__EMSCRIPTEN__)
    bool ok = storage_save("identity", text, strlen(text));
#else
    /* Never silently fall back to plaintext JSON storage. */
    bool ok = local_db_available() && local_db_save_identity(text, strlen(text));
#endif
    if (ok)
        g_identity_dirty = false;
    else
        p2p_log("Could not save local identity database");
    cJSON_free(text);
    return ok;
}

static void ensure_friend_token(void)
{
    if (!g_identity)
        return;
    if (jstr(g_identity, "friendToken", "")[0])
        return;
    char token[32];
    random_hex(token, sizeof(token), 8);
    jset_str(g_identity, "friendToken", token);
    save_identity();
}

#if !defined(__EMSCRIPTEN__)
static void archive_legacy_file(const char *key)
{
    char src[600];
    char dst[640];
    snprintf(src, sizeof(src), "%s/%s.json", g_data_dir, key);
    snprintf(dst, sizeof(dst), "%s/%s.json.migrated", g_data_dir, key);
    if (access(src, F_OK) == 0)
#ifdef _WIN32
        (void)ember_replace_file(src, dst);
#else
        (void)rename(src, dst);
#endif
}
#endif

static void mark_store_dirty(void)
{
    g_store_dirty = true;
    save_store();
}

static void mark_identity_dirty(void)
{
    g_identity_dirty = true;
    save_identity();
}


static int store_next_id(void)
{
    if (!g_store)
        return random_range(1000, 99999999);
    int id = json_int(g_store, "nextId", 0);
    if (id < 1000 || id >= 100000000)
        id = random_range(1000, 50000000);
    int result = id;
    id++;
    if (id >= 100000000)
        id = 1000;
    jset_int(g_store, "nextId", id);
    g_store_dirty = true;
    return result;
}

static cJSON *create_default_store(void)
{
    cJSON *root = cJSON_CreateObject();
    if (!root)
        return NULL;
    cJSON_AddNumberToObject(root, "version", 1);
    cJSON_AddNumberToObject(root, "nextId", random_range(1000, 50000000));
    cJSON_AddArrayToObject(root, "guilds");
    cJSON_AddArrayToObject(root, "dms");
    cJSON_AddArrayToObject(root, "friends");
    cJSON_AddArrayToObject(root, "incoming");
    cJSON_AddArrayToObject(root, "outgoing");
    cJSON_AddArrayToObject(root, "knownPeers");
    cJSON_AddArrayToObject(root, "attachments");
    cJSON_AddArrayToObject(root, "blocked");

    return root;
}

static void ensure_store_shape(void)
{
    if (!g_store)
        return;
    if (!cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(g_store, "guilds"))) {
        cJSON *fresh = create_default_store();
        if (fresh) {
            cJSON_Delete(g_store);
            g_store = fresh;
            return;
        }
    }
    cJSON *guilds = ensure_array(g_store, "guilds");
    ensure_array(g_store, "dms");
    ensure_array(g_store, "friends");
    ensure_array(g_store, "incoming");
    ensure_array(g_store, "outgoing");
    ensure_array(g_store, "knownPeers");
    ensure_array(g_store, "attachments");
    ensure_array(g_store, "blocked");

    for (int i = cJSON_GetArraySize(guilds) - 1; i >= 0; --i) {
        cJSON *guild = cJSON_GetArrayItem(guilds, i);
        if (json_int(guild, "id", 0) == LEGACY_GUILD_ID) {
            cJSON_DeleteItemFromArray(guilds, i);
            g_store_dirty = true;
            continue;
        }
        cJSON *channel = NULL;
        cJSON_ArrayForEach(channel, ensure_array(guild, "channels"))
            ensure_array(channel, "messages");
    }
    cJSON *dms = ensure_array(g_store, "dms");
    cJSON *dm = NULL;
    cJSON_ArrayForEach(dm, dms) {
        ensure_array(dm, "messages");
        ensure_array(dm, "recipients");
    }
}

static void load_local_state(void)
{
    if (g_storage_ready)
        return;
    resolve_data_dir();
#if !defined(__EMSCRIPTEN__)
    char db_error[384] = "";
    if (!local_db_open(g_data_dir, db_error, sizeof(db_error))) {
        char message[440];
        snprintf(message, sizeof(message),
                 "Encrypted local database unavailable: %s",
                 db_error[0] ? db_error : "OS keystore unavailable");
        p2p_log(message);
        /* Fail closed: do NOT fall back to plaintext conversations.json or
         * overwrite existing encrypted data. */
        if (!g_store)
            g_store = create_default_store();
        return;
    }
#endif

    size_t len = 0;
    char *raw = NULL;
    bool store_migrated = false;
#if defined(__EMSCRIPTEN__)
    raw = storage_load("conversations", &len);
#else
    if (local_db_available()) {
        raw = local_db_load_store(&len);
        if (!raw) {
            raw = storage_load("conversations", &len);
            store_migrated = raw != NULL;
        }
    }
#endif
    if (raw) {
        g_store = cJSON_ParseWithLength(raw, len);
        free(raw);
    }
    if (!g_store) {
        g_store = create_default_store();
        g_store_dirty = true;
    }
    ensure_store_shape();
    if (store_migrated) {
        if (save_store_now()) {
#if !defined(__EMSCRIPTEN__)
            archive_legacy_file("conversations");
#endif
        }
        store_migrated = false;
    }

    len = 0;
    raw = NULL;
    bool identity_migrated = false;
#if defined(__EMSCRIPTEN__)
    raw = storage_load("identity", &len);
#else
    if (local_db_available()) {
        raw = local_db_load_identity(&len);
        if (!raw) {
            raw = storage_load("identity", &len);
            identity_migrated = raw != NULL;
        }
    } else {
        raw = storage_load("identity", &len);
    }
#endif
    if (raw) {
        g_identity = cJSON_ParseWithLength(raw, len);
        free(raw);
    }
    if (g_identity) {
        const char *peer = jstr(g_identity, "peerId", "");
        int uid = json_int(g_identity, "userId", 0);
        const char *name = jstr(g_identity, "displayName", "");
        if (!peer[0] || uid < 1 || !name[0]) {
            cJSON_Delete(g_identity);
            g_identity = NULL;
        }
    }
    if (g_identity && identity_migrated) {
        if (save_identity()) {
#if !defined(__EMSCRIPTEN__)
            archive_legacy_file("identity");
#endif
        }
    }
    if (g_store_dirty)
        save_store();
    g_storage_ready = true;
    if (g_identity)
        ensure_friend_token();
}

static void sync_self_from_identity(void)
{
    memset(g_self_peer_id, 0, sizeof(g_self_peer_id));
    memset(g_self_display_name, 0, sizeof(g_self_display_name));
    memset(g_self_username, 0, sizeof(g_self_username));
    memset(g_self_email, 0, sizeof(g_self_email));
    memset(g_self_about, 0, sizeof(g_self_about));
    copy_text(g_self_accent_color, sizeof(g_self_accent_color), "#FFB68C");
    g_self_user_id = 0;
    if (!g_identity)
        return;
    copy_text(g_self_peer_id, sizeof(g_self_peer_id),
              jstr(g_identity, "peerId", ""));
    g_self_user_id = json_int(g_identity, "userId", 0);
    copy_text(g_self_display_name, sizeof(g_self_display_name),
              jstr(g_identity, "displayName", ""));
    copy_text(g_self_username, sizeof(g_self_username),
              jstr(g_identity, "username", ""));
    copy_text(g_self_email, sizeof(g_self_email),
              jstr(g_identity, "email", ""));
    copy_text(g_self_about, sizeof(g_self_about),
              jstr(g_identity, "about", ""));
    {
        const char *accent = jstr(g_identity, "accentColor", "#FFB68C");
        if (accent[0] == '#' && strlen(accent) == 7)
            copy_text(g_self_accent_color, sizeof(g_self_accent_color), accent);
        else
            copy_text(g_self_accent_color, sizeof(g_self_accent_color),
                      "#FFB68C");
    }
    copy_text(g_self_presence, sizeof(g_self_presence),
              jstr(g_identity, "presence", "online"));
}


static cJSON *guild_find(int id)
{
    cJSON *guilds = ensure_array(g_store, "guilds");
    cJSON *guild = NULL;
    cJSON_ArrayForEach(guild, guilds) {
        if (json_int(guild, "id", 0) == id)
            return guild;
    }
    return NULL;
}

static cJSON *guild_find_by_name(const char *name)
{
    cJSON *guilds = ensure_array(g_store, "guilds");
    cJSON *guild = NULL;
    cJSON_ArrayForEach(guild, guilds) {
        if (strcasecmp(jstr(guild, "name", ""), name ? name : "") == 0)
            return guild;
    }
    return NULL;
}

static cJSON *guild_channel_find(cJSON *guild, int id)
{
    cJSON *channels =
        guild ? cJSON_GetObjectItemCaseSensitive(guild, "channels") : NULL;
    cJSON *channel = NULL;
    cJSON_ArrayForEach(channel, channels) {
        if (json_int(channel, "id", 0) == id)
            return channel;
    }
    return NULL;
}

static cJSON *guild_channel_find_by_name(cJSON *guild, const char *name)
{
    cJSON *channels =
        guild ? cJSON_GetObjectItemCaseSensitive(guild, "channels") : NULL;
    cJSON *channel = NULL;
    cJSON_ArrayForEach(channel, channels) {
        if (strcasecmp(jstr(channel, "name", ""), name ? name : "") == 0)
            return channel;
    }
    return NULL;
}

static cJSON *dm_find(int id)
{
    cJSON *dms = ensure_array(g_store, "dms");
    cJSON *dm = NULL;
    cJSON_ArrayForEach(dm, dms) {
        if (json_int(dm, "id", 0) == id)
            return dm;
    }
    return NULL;
}

static cJSON *dm_find_by_peer(const char *peer_id)
{
    if (!peer_id || !peer_id[0])
        return NULL;
    cJSON *dms = ensure_array(g_store, "dms");
    cJSON *dm = NULL;
    cJSON_ArrayForEach(dm, dms) {
        if (strcmp(jstr(dm, "peerPeerId", ""), peer_id) == 0)
            return dm;
    }
    return NULL;
}

static cJSON *dm_find_by_user_id(int user_id)
{
    cJSON *dms = ensure_array(g_store, "dms");
    cJSON *dm = NULL;
    cJSON_ArrayForEach(dm, dms) {
        if (json_int(dm, "peerUserId", 0) == user_id)
            return dm;
    }
    return NULL;
}

static cJSON *channel_find_any(int id, bool *is_dm, cJSON **owner_out)
{
    if (is_dm)
        *is_dm = false;
    if (owner_out)
        *owner_out = NULL;
    cJSON *guilds = ensure_array(g_store, "guilds");
    cJSON *guild = NULL;
    cJSON_ArrayForEach(guild, guilds) {
        cJSON *channel = guild_channel_find(guild, id);
        if (channel) {
            if (owner_out)
                *owner_out = guild;
            return channel;
        }
    }
    cJSON *dm = dm_find(id);
    if (dm) {
        if (is_dm)
            *is_dm = true;
        if (owner_out)
            *owner_out = dm;
        return dm;
    }
    return NULL;
}

static cJSON *channel_messages(cJSON *channel)
{
    return channel ? ensure_array(channel, "messages") : NULL;
}

static cJSON *message_find_in_array(cJSON *messages, int id, int *index_out)
{
    if (index_out)
        *index_out = -1;
    if (!cJSON_IsArray(messages))
        return NULL;
    int count = cJSON_GetArraySize(messages);
    for (int i = 0; i < count; ++i) {
        cJSON *item = cJSON_GetArrayItem(messages, i);
        if (json_int(item, "id", 0) == id) {
            if (index_out)
                *index_out = i;
            return item;
        }
    }
    return NULL;
}

static cJSON *message_find_any(int id, cJSON **channel_out, bool *is_dm_out,
                               int *index_out)
{
    if (channel_out)
        *channel_out = NULL;
    if (is_dm_out)
        *is_dm_out = false;
    if (index_out)
        *index_out = -1;
    cJSON *guilds = ensure_array(g_store, "guilds");
    cJSON *guild = NULL;
    cJSON_ArrayForEach(guild, guilds) {
        cJSON *channels = cJSON_GetObjectItemCaseSensitive(guild, "channels");
        cJSON *channel = NULL;
        cJSON_ArrayForEach(channel, channels) {
            int idx = -1;
            cJSON *msg =
                message_find_in_array(channel_messages(channel), id, &idx);
            if (msg) {
                if (channel_out)
                    *channel_out = channel;
                if (index_out)
                    *index_out = idx;
                return msg;
            }
        }
    }
    cJSON *dms = ensure_array(g_store, "dms");
    cJSON *dm = NULL;
    cJSON_ArrayForEach(dm, dms) {
        int idx = -1;
        cJSON *msg = message_find_in_array(channel_messages(dm), id, &idx);
        if (msg) {
            if (channel_out)
                *channel_out = dm;
            if (is_dm_out)
                *is_dm_out = true;
            if (index_out)
                *index_out = idx;
            return msg;
        }
    }
    return NULL;
}

static cJSON *channel_last_top_message(cJSON *channel)
{
    cJSON *messages = channel_messages(channel);
    if (!cJSON_IsArray(messages))
        return NULL;
    int count = cJSON_GetArraySize(messages);
    for (int i = count - 1; i >= 0; --i) {
        cJSON *msg = cJSON_GetArrayItem(messages, i);
        if (!blocked_user_id(json_int(msg, "senderId", 0)))
            return msg;
    }
    return NULL;
}

static void message_preview(const cJSON *msg, char *out, size_t out_size)
{
    if (!out || out_size == 0)
        return;
    out[0] = '\0';
    if (!msg)
        return;
    const char *content = jstr(msg, "content", "");
    if (content[0]) {
        snprintf(out, out_size, "%.140s", content);
        return;
    }
    const cJSON *attachments =
        cJSON_GetObjectItemCaseSensitive(msg, "attachments");
    if (cJSON_IsArray(attachments) &&
        cJSON_GetArraySize(attachments) > 0) {
        snprintf(out, out_size, "Attachment");
        return;
    }
}

static int channel_unread_count(cJSON *channel)
{
    cJSON *messages = channel_messages(channel);
    if (!cJSON_IsArray(messages))
        return 0;
    const char *last_read_at = jstr(channel, "lastReadAt", "");
    int unread = 0;
    cJSON *msg = NULL;
    cJSON_ArrayForEach(msg, messages) {
        if (json_int(msg, "senderId", 0) == g_self_user_id)
            continue;
        if (blocked_user_id(json_int(msg, "senderId", 0)))
            continue;
        if (last_read_at[0] &&
            strcmp(jstr(msg, "createdAt", ""), last_read_at) <= 0)
            continue;
        ++unread;
    }
    return unread;
}

static cJSON *user_public_self(void)
{
    cJSON *user = cJSON_CreateObject();
    if (!user)
        return NULL;
    cJSON_AddNumberToObject(user, "id", g_self_user_id);
    cJSON_AddStringToObject(user, "displayName", g_self_display_name);
    cJSON_AddStringToObject(user, "username", g_self_username);
    cJSON_AddStringToObject(user, "email", g_self_email);
    cJSON_AddStringToObject(user, "about", g_self_about);
    cJSON_AddStringToObject(user, "accentColor", g_self_accent_color);
    cJSON_AddStringToObject(user, "presence", g_self_presence);
    return user;
}

static cJSON *identity_response(void)
{
    cJSON *out = cJSON_CreateObject();
    if (!out)
        return NULL;
    cJSON_AddNumberToObject(out, "id", g_self_user_id);
    cJSON_AddStringToObject(out, "displayName", g_self_display_name);
    cJSON_AddStringToObject(out, "username", g_self_username);
    cJSON_AddStringToObject(out, "email", g_self_email);
    cJSON_AddStringToObject(out, "about", g_self_about);
    cJSON_AddStringToObject(out, "accentColor", g_self_accent_color);
    cJSON_AddStringToObject(out, "presence", g_self_presence);
    cJSON_AddBoolToObject(out, "notificationsEnabled",
                          jbool(g_identity, "notificationsEnabled", true));
    cJSON_AddStringToObject(out, "peerId", g_self_peer_id);
    cJSON *user = user_public_self();
    if (user)
        cJSON_AddItemToObject(out, "user", user);
    return out;
}


static int compare_message_order(const cJSON *a, const cJSON *b)
{
    const char *ac = jstr(a, "createdAt", "");
    const char *bc = jstr(b, "createdAt", "");
    int cmp = strcmp(ac, bc);
    if (cmp != 0)
        return cmp;
    int ai = json_int(a, "id", 0);
    int bi = json_int(b, "id", 0);
    return ai < bi ? -1 : (ai > bi ? 1 : 0);
}


static cJSON *message_find_by(cJSON *messages, int id, int sender, int *index_out)
{
    int i = 0;
    cJSON *item = NULL;
    cJSON_ArrayForEach(item, messages) {
        if (json_int(item, "id", 0) == id &&
            json_int(item, "senderId", 0) == sender) {
            if (index_out)
                *index_out = i;
            return item;
        }
        ++i;
    }
    return NULL;
}


#define TOMBSTONE_LIMIT 500
static void message_delete_record(cJSON *channel, int id, int sender)
{
    cJSON *list = ensure_array(channel, "deleted");
    if (!message_find_by(list, id, sender, NULL)) {
        cJSON *t = cJSON_CreateObject();
        if (t) {
            cJSON_AddNumberToObject(t, "id", id);
            cJSON_AddNumberToObject(t, "senderId", sender);
            cJSON_AddItemToArray(list, t);
            if (cJSON_GetArraySize(list) > TOMBSTONE_LIMIT)
                cJSON_DeleteItemFromArray(list, 0);
            g_store_dirty = true;
        }
    }
    cJSON *messages = channel_messages(channel);
    int idx = -1;
    if (message_find_by(messages, id, sender, &idx)) {
        cJSON_DeleteItemFromArray(messages, idx);
        g_store_dirty = true;
    }
}


static bool message_insert(cJSON *channel, cJSON *msg)
{
    if (!channel || !msg)
        return false;
    cJSON *messages = channel_messages(channel);
    if (!messages) {
        cJSON_Delete(msg);
        return false;
    }
    int id = json_int(msg, "id", 0);
    int sender = json_int(msg, "senderId", 0);
    if (id < 1 || message_find_by(messages, id, sender, NULL) ||
        message_find_by(cJSON_GetObjectItemCaseSensitive(channel, "deleted"),
                        id, sender, NULL)) {
        cJSON_Delete(msg);
        return false;
    }
    int insert_at = 0;
    cJSON *existing = messages->child;
    while (existing && compare_message_order(msg, existing) >= 0) {
        existing = existing->next;
        ++insert_at;
    }
    if (!existing)
        cJSON_AddItemToArray(messages, msg);
    else
        cJSON_InsertItemInArray(messages, insert_at, msg);
    g_store_dirty = true;
    return true;
}

static cJSON *message_duplicate_for_view(cJSON *channel, cJSON *msg)
{
    (void)channel;
    if (blocked_user_id(json_int(msg, "senderId", 0)))
        return NULL;
    cJSON *copy = cJSON_Duplicate(msg, true);
    if (!copy)
        return NULL;
    cJSON_DeleteItemFromObjectCaseSensitive(copy, "replyCount");
    return copy;
}

static cJSON *message_attachments_from_ids(const cJSON *ids)
{
    cJSON *out = cJSON_CreateArray();
    if (!out)
        return NULL;
    if (!cJSON_IsArray(ids))
        return out;
    cJSON *attachments = ensure_array(g_store, "attachments");
    int count = cJSON_GetArraySize(ids);
    for (int i = 0; i < count; ++i) {
        const cJSON *id_item = cJSON_GetArrayItem(ids, i);
        if (!cJSON_IsNumber(id_item))
            continue;
        int wanted = id_item->valueint;
        cJSON *stored = NULL;
        cJSON *it = NULL;
        cJSON_ArrayForEach(it, attachments) {
            if (json_int(it, "id", 0) == wanted) {
                stored = it;
                break;
            }
        }
        if (!stored)
            continue;
        cJSON *copy = cJSON_CreateObject();
        if (!copy)
            continue;
        cJSON_AddNumberToObject(copy, "id", wanted);
        cJSON_AddStringToObject(copy, "filename",
                                jstr(stored, "filename", "attachment"));
        cJSON_AddStringToObject(copy, "contentType",
                                jstr(stored, "contentType",
                                     "application/octet-stream"));
        cJSON_AddNumberToObject(copy, "size", json_int(stored, "size", 0));
        char url[256];
        snprintf(url, sizeof(url), "aroma-attachment://%d/%s", wanted,
                 jstr(stored, "filename", "attachment"));
        cJSON_AddStringToObject(copy, "url", url);
        cJSON_AddItemToArray(out, copy);
    }
    return out;
}

static cJSON *build_self_message(const char *content, const cJSON *attachment_ids,
                                 cJSON *channel, int reply_to_id)
{
    cJSON *root = NULL;
    cJSON *reply = NULL;
    if (reply_to_id > 0) {
        cJSON *messages = channel_messages(channel);
        root = message_find_in_array(messages, reply_to_id, NULL);
        if (!root)
            return NULL;
        reply = cJSON_CreateObject();
        if (reply) {
            const cJSON *author =
                cJSON_GetObjectItemCaseSensitive(root, "author");
            cJSON_AddStringToObject(
                reply, "senderName",
                jstr(author, "displayName",
                     jstr(root, "senderName", "Someone")));
            char preview[160];
            message_preview(root, preview, sizeof(preview));
            cJSON_AddStringToObject(reply, "content", preview);
        }
    }
    cJSON *msg = cJSON_CreateObject();
    if (!msg) {
        cJSON_Delete(reply);
        return NULL;
    }
    int id = store_next_id();
    char created[32];
    now_iso(created, sizeof(created));
    cJSON_AddNumberToObject(msg, "id", id);
    cJSON_AddNumberToObject(msg, "senderId", g_self_user_id);
    cJSON *author = user_public_self();
    if (author)
        cJSON_AddItemToObject(msg, "author", author);
    cJSON_AddStringToObject(msg, "content", content ? content : "");
    cJSON_AddStringToObject(msg, "createdAt", created);
    cJSON_AddBoolToObject(msg, "pinned", false);
    if (reply_to_id > 0) {
        cJSON_AddNumberToObject(msg, "replyToId", reply_to_id);
        if (reply)
            cJSON_AddItemToObject(msg, "replyTo", reply);
        else
            cJSON_Delete(reply);
    } else if (reply) {
        cJSON_Delete(reply);
    }
    cJSON *attachments = message_attachments_from_ids(attachment_ids);
    cJSON_AddItemToObject(msg, "attachments",
                          attachments ? attachments : cJSON_CreateArray());
    return msg;
}


static bool peer_is_online(const P2PPeer *peer);
static P2PPeer *peer_find_by_id(const char *peer_id);
static P2PPeer *peer_find_by_user_id(int user_id);


static cJSON *guild_payload(cJSON *guild)
{
    cJSON *out = cJSON_CreateObject();
    if (!out)
        return NULL;
    int id = json_int(guild, "id", 0);
    cJSON_AddNumberToObject(out, "id", id);
    cJSON_AddStringToObject(out, "name", jstr(guild, "name", "Server"));
    cJSON_AddStringToObject(out, "description",
                            jstr(guild, "description", ""));
    cJSON_AddStringToObject(out, "iconColor",
                            jstr(guild, "iconColor", "#FFB68C"));
    cJSON_AddNumberToObject(out, "permissions", json_int(guild, "permissions", 31));
    cJSON_AddBoolToObject(out, "discoverable",
                          jbool(guild, "discoverable", true));
    cJSON_AddBoolToObject(out, "owner", jbool(guild, "owner", true));
    int members = 1;
    for (int i = 0; i < P2P_MAX_PEERS; ++i) {
        if (g_peers[i].used && time(NULL) - g_peers[i].last_seen <= P2P_PEER_TIMEOUT)
            ++members;
    }
    cJSON_AddNumberToObject(out, "memberCount", members);
    cJSON *channels = cJSON_CreateArray();
    cJSON *stored_channels = cJSON_GetObjectItemCaseSensitive(guild, "channels");
    cJSON *channel = NULL;
    cJSON_ArrayForEach(channel, stored_channels) {
        cJSON *copy = cJSON_CreateObject();
        if (!copy)
            continue;
        cJSON_AddNumberToObject(copy, "id", json_int(channel, "id", 0));
        cJSON_AddNumberToObject(copy, "guildId", id);
        cJSON_AddStringToObject(copy, "name", jstr(channel, "name", "channel"));
        cJSON_AddStringToObject(copy, "topic", jstr(channel, "topic", ""));
        cJSON_AddStringToObject(copy, "kind", jstr(channel, "kind", "text"));
        cJSON_AddStringToObject(copy, "category", jstr(channel, "category", ""));
        cJSON_AddNumberToObject(copy, "position", json_int(channel, "position", 0));
        cJSON_AddNumberToObject(copy, "permissions", json_int(guild, "permissions", 31));
        cJSON_AddNumberToObject(copy, "unreadCount", channel_unread_count(channel));
        cJSON *last = channel_last_top_message(channel);
        if (last) {
            cJSON *lm = cJSON_CreateObject();
            char preview[160];
            message_preview(last, preview, sizeof(preview));
            cJSON_AddStringToObject(lm, "content", preview);
            const cJSON *author = cJSON_GetObjectItemCaseSensitive(last, "author");
            cJSON_AddStringToObject(
                lm, "senderName",
                jstr(author, "displayName", jstr(last, "senderName", "Someone")));
            cJSON_AddStringToObject(lm, "createdAt",
                                    jstr(last, "createdAt", ""));
            cJSON_AddItemToObject(copy, "lastMessage", lm);
        }
        cJSON_AddItemToArray(channels, copy);
    }
    cJSON_AddItemToObject(out, "channels", channels);
    return out;
}

static cJSON *channel_summary(cJSON *channel, bool is_dm)
{
    cJSON *out = cJSON_CreateObject();
    if (!out)
        return NULL;
    int id = json_int(channel, "id", 0);
    cJSON_AddNumberToObject(out, "id", id);
    cJSON_AddStringToObject(out, "name", jstr(channel, "name", "channel"));
    cJSON_AddNumberToObject(out, "unreadCount", channel_unread_count(channel));
    cJSON *last = channel_last_top_message(channel);
    if (last) {
        cJSON *lm = cJSON_CreateObject();
        char preview[160];
        message_preview(last, preview, sizeof(preview));
        cJSON_AddStringToObject(lm, "content", preview);
        const cJSON *author = cJSON_GetObjectItemCaseSensitive(last, "author");
        cJSON_AddStringToObject(
            lm, "senderName",
            jstr(author, "displayName", jstr(last, "senderName", "Someone")));
        cJSON_AddStringToObject(lm, "createdAt",
                                jstr(last, "createdAt", ""));
        cJSON_AddItemToObject(out, "lastMessage", lm);
    }
    cJSON_AddNumberToObject(out, "lastReadMessageId",
                            json_int(channel, "lastReadMessageId", 0));
    if (!is_dm) {
        cJSON_AddNumberToObject(out, "guildId", json_int(channel, "guildId", 0));
        cJSON_AddStringToObject(out, "topic", jstr(channel, "topic", ""));
        cJSON_AddStringToObject(out, "kind", jstr(channel, "kind", "text"));
        cJSON_AddStringToObject(out, "category", jstr(channel, "category", ""));
        cJSON_AddNumberToObject(out, "position", json_int(channel, "position", 0));
        cJSON_AddNumberToObject(out, "permissions", 31);
    } else {
        cJSON_AddStringToObject(out, "kind", jstr(channel, "kind", "dm"));
        cJSON_AddNumberToObject(out, "position", json_int(channel, "position", 0));
        cJSON_AddNumberToObject(out, "peerLastReadMessageId",
                                json_int(channel, "peerLastReadMessageId", 0));
        cJSON_AddNumberToObject(out, "peerUserId",
                                json_int(channel, "peerUserId", 0));
        P2PPeer *peer = peer_find_by_id(jstr(channel, "peerPeerId", ""));
        if (!peer)
            peer = peer_find_by_user_id(json_int(channel, "peerUserId", 0));
        const char *peer_presence = peer_is_online(peer)
                                        ? (peer->presence[0]
                                               ? peer->presence
                                               : "online")
                                        : "offline";
        cJSON_AddStringToObject(out, "peerPresence", peer_presence);
        cJSON *recipients =
            cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(channel,
                                                             "recipients"),
                            true);
        cJSON_AddItemToObject(out, "recipients",
                              recipients ? recipients : cJSON_CreateArray());
    }
    return out;
}


static bool peer_is_online(const P2PPeer *peer)
{
    return peer && peer->used && peer->online &&
           time(NULL) - peer->last_seen <= P2P_PEER_TIMEOUT;
}

static P2PPeer *peer_find_by_id(const char *peer_id)
{
    if (!peer_id || !peer_id[0])
        return NULL;
    for (int i = 0; i < P2P_MAX_PEERS; ++i) {
        if (g_peers[i].used && strcmp(g_peers[i].peer_id, peer_id) == 0)
            return &g_peers[i];
    }
    return NULL;
}

static P2PPeer *peer_find_by_user_id(int user_id)
{
    if (user_id < 1)
        return NULL;
    for (int i = 0; i < P2P_MAX_PEERS; ++i) {
        if (g_peers[i].used && g_peers[i].user_id == user_id)
            return &g_peers[i];
    }
    return NULL;
}

static P2PPeer *peer_find_or_add(const char *peer_id)
{
    P2PPeer *existing = peer_find_by_id(peer_id);
    if (existing)
        return existing;
    P2PPeer *slot = NULL;
    for (int i = 0; i < P2P_MAX_PEERS; ++i) {
        if (!g_peers[i].used) {
            slot = &g_peers[i];
            break;
        }
    }
    if (!slot) {
        time_t oldest = 0;
        for (int i = 0; i < P2P_MAX_PEERS; ++i) {
            if (!slot || g_peers[i].last_seen < oldest) {
                slot = &g_peers[i];
                oldest = g_peers[i].last_seen;
            }
        }
    }
    if (!slot)
        return NULL;
    memset(slot, 0, sizeof(*slot));
    slot->used = true;
    copy_text(slot->peer_id, sizeof(slot->peer_id), peer_id);
    copy_text(slot->presence, sizeof(slot->presence), "online");
    return slot;
}

static void known_peer_upsert(const P2PPeer *peer)
{
    if (!peer || !peer->used || !peer->peer_id[0])
        return;
    cJSON *known = ensure_array(g_store, "knownPeers");
    if (!known)
        return;
    cJSON *it = NULL;
    cJSON *found = NULL;
    cJSON_ArrayForEach(it, known) {
        if (strcmp(jstr(it, "peerId", ""), peer->peer_id) == 0) {
            found = it;
            break;
        }
    }
    if (!found) {
        found = cJSON_CreateObject();
        if (!found)
            return;
        cJSON_AddStringToObject(found, "peerId", peer->peer_id);
        cJSON_AddItemToArray(known, found);
    }
    bool changed = false;
    if (json_int(found, "userId", 0) != peer->user_id) {
        jset_int(found, "userId", peer->user_id);
        changed = true;
    }
    if (strcmp(jstr(found, "displayName", ""), peer->display_name) != 0) {
        jset_str(found, "displayName", peer->display_name);
        changed = true;
    }
    if (strcmp(jstr(found, "username", ""), peer->username) != 0) {
        jset_str(found, "username", peer->username);
        changed = true;
    }
    if (strcmp(jstr(found, "email", ""), peer->email) != 0) {
        jset_str(found, "email", peer->email);
        changed = true;
    }
    if (strcmp(jstr(found, "presence", ""), peer->presence) != 0) {
        jset_str(found, "presence", peer->presence);
        changed = true;
    }
    if (strstr(peer->ip, ".onion") &&
        strcmp(jstr(found, "host", ""), peer->ip) != 0) {
        jset_str(found, "host", peer->ip);
        changed = true;
    }
    if (peer->port > 0 && json_int(found, "port", 0) != peer->port) {
        jset_int(found, "port", peer->port);
        changed = true;
    }
    if (changed)
        mark_store_dirty();
}

static cJSON *known_peer_find_by_username(const char *username)
{
    if (!username || !username[0])
        return NULL;
    const char *needle = username;
    if (needle[0] == '@')
        ++needle;
    cJSON *known = ensure_array(g_store, "knownPeers");
    cJSON *it = NULL;
    cJSON_ArrayForEach(it, known) {
        const char *u = jstr(it, "username", "");
        if (strcasecmp(u, needle) == 0 ||
            strcasecmp(jstr(it, "email", ""), needle) == 0)
            return it;
    }

    for (int i = 0; i < P2P_MAX_PEERS; ++i) {
        P2PPeer *p = &g_peers[i];
        if (!p->used)
            continue;
        if (strcasecmp(p->username, needle) == 0 ||
            strcasecmp(p->email, needle) == 0) {
            known_peer_upsert(p);
            known = ensure_array(g_store, "knownPeers");
            cJSON_ArrayForEach(it, known) {
                if (strcmp(jstr(it, "peerId", ""), p->peer_id) == 0)
                    return it;
            }
        }
    }
    return NULL;
}

static bool peer_update_voice(P2PPeer *peer, int channel_id, const char *session,
                              bool mute, bool deaf, bool video)
{
    if (!peer)
        return false;
    if (channel_id > 0 && channel_id == g_ring_channel)
        g_ring_answered = true;
    bool changed = peer->voice_channel_id != channel_id ||
                   strcmp(peer->voice_session_id, session ? session : "") != 0 ||
                   peer->self_mute != mute || peer->self_deaf != deaf ||
                   peer->video != video;
    if (changed) {
        peer->voice_channel_id = channel_id;
        copy_text(peer->voice_session_id, sizeof(peer->voice_session_id),
                  session ? session : "");
        peer->self_mute = mute;
        peer->self_deaf = deaf;
        peer->video = video;
        g_event_flags |= P2P_EVENT_VOICE;
    }
    return changed;
}

static void peer_update_from_obj(P2PPeer *peer, const cJSON *obj,
                                 const char *ip, int port_override)
{
    if (!peer || !obj)
        return;
    bool was_online = peer->online;
    char old_presence[sizeof(peer->presence)];
    char old_name[sizeof(peer->display_name)];
    copy_text(old_presence, sizeof(old_presence), peer->presence);
    copy_text(old_name, sizeof(old_name), peer->display_name);

    peer->user_id = json_int(obj, "userId", peer->user_id);
    const char *name = jstr(obj, "name", jstr(obj, "displayName", ""));
    if (name[0])
        copy_text(peer->display_name, sizeof(peer->display_name), name);
    const char *username = jstr(obj, "username", "");
    if (username[0])
        copy_text(peer->username, sizeof(peer->username), username);
    const char *email = jstr(obj, "email", "");
    if (email[0])
        copy_text(peer->email, sizeof(peer->email), email);
    const char *presence = jstr(obj, "presence", "online");
    if (presence[0])
        copy_text(peer->presence, sizeof(peer->presence), presence);
    bool onion = strstr(peer->ip, ".onion") != NULL;
    if (ip && ip[0] && !onion)
        copy_text(peer->ip, sizeof(peer->ip), ip);
    int port = onion ? 0 : json_int(obj, "port", 0);
    if (port > 0 && port < 65536)
        peer->port = port;
    else if (port_override > 0 && port_override < 65536)
        peer->port = port_override;
    peer->last_seen = time(NULL);
    peer->online = true;

    peer_update_voice(peer, json_int(obj, "voiceChannelId", 0),
                      jstr(obj, "voiceSessionId", ""),
                      jbool(obj, "selfMute", false),
                      jbool(obj, "selfDeaf", false),
                      jbool(obj, "video", false));

    if (!was_online || strcmp(old_presence, peer->presence) != 0 ||
        strcmp(old_name, peer->display_name) != 0)
        g_event_flags |= P2P_EVENT_PRESENCE | P2P_EVENT_CHANNELS;
    known_peer_upsert(peer);
}


static void set_nonblocking(int fd)
{
#if defined(_WIN32)
    ember_set_nonblocking(fd);
#elif !defined(__EMSCRIPTEN__)
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0)
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
#else
    (void)fd;
#endif
}

static bool p2p_debug_enabled(void)
{
    static int enabled = -1;
    if (enabled < 0)
        enabled = getenv("AROMA_P2P_DEBUG") != NULL ? 1 : 0;
    return enabled != 0;
}

static P2PPeer *peer_find_by_id(const char *peer_id);
static P2PConn *conn_find_by_peer(const char *peer_id);
static bool peer_update_voice(P2PPeer *peer, int channel_id, const char *session,
                              bool mute, bool deaf, bool video);

static void conn_close(P2PConn *conn)
{
    if (!conn || !conn->used)
        return;
    if (p2p_debug_enabled())
        fprintf(stderr, "[p2p] close conn %s:%d init=%d hello=%d\n",
                conn->ip, conn->port, conn->initiated_by_us ? 1 : 0,
                conn->hello_received ? 1 : 0);
    if (conn->fd >= 0) {
#if !defined(__EMSCRIPTEN__)
        close(conn->fd);
#endif
        conn->fd = -1;
    }
    char gone[64] = "";
    if (conn->hello_received)
        copy_text(gone, sizeof(gone), conn->peer_id);
    if (conn->incap <= g_total_conn_mem)
        g_total_conn_mem -= conn->incap;
    else
        g_total_conn_mem = 0;
    if (conn->outcap <= g_total_conn_mem)
        g_total_conn_mem -= conn->outcap;
    else
        g_total_conn_mem = 0;
    free(conn->inbuf);
    free(conn->outbuf);
    e2ee_noise_free(&conn->noise);
    e2ee_secure_zero(conn->e2ee_key, sizeof(conn->e2ee_key));
    memset(conn, 0, sizeof(*conn));
    conn->fd = -1;
    P2PPeer *peer = gone[0] && !conn_find_by_peer(gone) ? peer_find_by_id(gone) : NULL;
    if (peer) {
        peer->online = false;
        peer_update_voice(peer, 0, "", false, false, false);
        g_event_flags |= P2P_EVENT_PRESENCE | P2P_EVENT_CHANNELS;
    }
}

static P2PConn *conn_alloc(int fd, const char *ip, int port, bool initiated)
{
    int unauth_count = 0;
    int ip_count = 0;
    bool is_loopback = ip && (strcmp(ip, "127.0.0.1") == 0 ||
                              strcmp(ip, "::1") == 0 ||
                              strcmp(ip, "localhost") == 0);
    for (int i = 0; i < P2P_MAX_CONNS; ++i) {
        if (!g_conns[i].used)
            continue;
        if (!g_conns[i].hello_received && !g_conns[i].e2ee_ready)
            unauth_count++;
        if (ip && ip[0] && strcmp(g_conns[i].ip, ip) == 0)
            ip_count++;
    }
    if (!initiated && unauth_count >= P2P_MAX_UNAUTH_CONNS)
        return NULL;
    if (!initiated && ip && ip[0]) {
        int limit = is_loopback ? P2P_MAX_CONNS_LOOPBACK : P2P_MAX_CONNS_PER_IP;
        if (ip_count >= limit)
            return NULL;
    }
    P2PConn *conn = NULL;
    for (int i = 0; i < P2P_MAX_CONNS; ++i) {
        if (!g_conns[i].used) {
            conn = &g_conns[i];
            break;
        }
    }
    if (!conn)
        return NULL;
    memset(conn, 0, sizeof(*conn));
    conn->used = true;
    conn->fd = fd;
    conn->initiated_by_us = initiated;
    conn->connecting = false;
    conn->last_activity = conn->opened_at = conn->last_recv = time(NULL);
    copy_text(conn->ip, sizeof(conn->ip), ip);
    conn->port = port;
    return conn;
}

static bool conn_can_grow_global_mem(size_t old_cap, size_t new_cap)
{
    if (new_cap <= old_cap)
        return true;
    size_t delta = new_cap - old_cap;
    return g_total_conn_mem <= P2P_GLOBAL_MEM_LIMIT &&
           delta <= P2P_GLOBAL_MEM_LIMIT - g_total_conn_mem;
}

static bool conn_append(P2PConn *conn, const char *data, size_t len)
{
    if (!conn || !conn->used || !data || len == 0)
        return false;
    if (conn->outoff) {
        conn->outlen -= conn->outoff;
        memmove(conn->outbuf, conn->outbuf + conn->outoff, conn->outlen);
        conn->outoff = 0;
    }
    if (len > P2P_OUTBUF_LIMIT || conn->outlen > P2P_OUTBUF_LIMIT - len)
        return false;
    if (conn->outlen + len + 1 > conn->outcap) {
        size_t need = conn->outlen + len + 1;
        size_t cap = conn->outcap ? conn->outcap : 4096;
        while (cap < need) {
            if (cap > SIZE_MAX / 2) {
                cap = need;
                break;
            }
            cap *= 2;
        }
        if (!conn_can_grow_global_mem(conn->outcap, cap))
            return false;
        char *grown = realloc(conn->outbuf, cap);
        if (!grown)
            return false;
        g_total_conn_mem += (cap - conn->outcap);
        conn->outbuf = grown;
        conn->outcap = cap;
    }
    memcpy(conn->outbuf + conn->outlen, data, len);
    conn->outlen += len;
    conn->outbuf[conn->outlen] = '\0';
    return true;
}

static bool conn_flush(P2PConn *conn)
{
    if (!conn || !conn->used || conn->connecting)
        return true;
    while (conn->outoff < conn->outlen) {
#if defined(__EMSCRIPTEN__)
        break;
#else
        ssize_t sent = send(conn->fd, conn->outbuf + conn->outoff,
                            conn->outlen - conn->outoff, MSG_NOSIGNAL);
        if (sent > 0) {
            conn->outoff += (size_t)sent;
            conn->last_activity = time(NULL);
            continue;
        }
        if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK ||
                         errno == EINTR))
            break;
        if (sent < 0) {
            conn_close(conn);
            return false;
        }
#endif
    }
    if (conn->outoff >= conn->outlen) {
        conn->outoff = 0;
        conn->outlen = 0;
        if (conn->outbuf)
            conn->outbuf[0] = '\0';
    }
    return true;
}

static cJSON *guild_ensure_from_meta(const cJSON *meta, int fallback_id);


#define P2P_ONION_PORT 17888

static void get_advertised_host(char *out, size_t out_size);
static P2PConn *conn_start_outgoing_address(const char *host, int port);
static void send_guild_sync_to_conn(P2PConn *conn);
static void send_history_to_conn(P2PConn *conn, P2PPeer *peer);
static bool conn_send_json(P2PConn *conn, const cJSON *obj);
static time_t g_last_server_dial;

static bool conn_granted(const P2PConn *conn, int guild_id)
{
    for (int i = 0; i < conn->grant_count; ++i)
        if (conn->grants[i] == guild_id)
            return true;
    return false;
}


static int msg_guild_id(const cJSON *obj)
{
    const char *type = jstr(obj, "type", "");
    const cJSON *meta = cJSON_GetObjectItemCaseSensitive(obj, "guild");
    int meta_id = cJSON_IsObject(meta) ? json_int(meta, "id", 0) : 0;
    if (strcmp(type, "server_auth") == 0)
        return 0;
    if (strcmp(type, "guild_sync") == 0)
        return meta_id > 0 ? meta_id : -1;
    int cid = json_int(obj, "channelId", 0);
    if (cid < 1)
        return 0;
    int claimed = json_int(obj, "guildId", 0);
    if (claimed > 0 && meta_id > 0 && claimed != meta_id)
        return -1;
    if (claimed < 1)
        claimed = meta_id;
    bool is_dm = false;
    cJSON *owner = NULL;
    if (channel_find_any(cid, &is_dm, &owner)) {
        if (is_dm)
            return 0;
        int id = json_int(owner, "id", 0);
        return id > 0 && (claimed < 1 || claimed == id) ? id : -1;
    }
    if (jbool(obj, "direct", false))
        return 0;
    if (claimed > 0)
        return claimed;
    return strcmp(type, "chat_message") == 0 ||
                   strcmp(type, "history_sync") == 0
               ? -1
               : 0;
}

static void send_server_auth(P2PConn *conn, cJSON *guild)
{
    char host[80];
    get_advertised_host(host, sizeof(host));
    cJSON *msg = cJSON_CreateObject();
    if (!msg)
        return;
    cJSON_AddStringToObject(msg, "type", "server_auth");
    cJSON_AddNumberToObject(msg, "guild", json_int(guild, "id", 0));
    cJSON_AddStringToObject(msg, "secret", jstr(guild, "secret", ""));
    cJSON_AddStringToObject(msg, "host", host);
    conn_send_json(conn, msg);
    cJSON_Delete(msg);
}

static void server_add_host(cJSON *guild, const char *host)
{
    if (!strstr(host, ".onion") || strlen(host) >= 80)
        return;
    cJSON *hosts = ensure_array(guild, "hosts");
    cJSON *item = NULL;
    cJSON_ArrayForEach(item, hosts) {
        if (cJSON_IsString(item) && strcmp(item->valuestring, host) == 0)
            return;
    }
    cJSON_AddItemToArray(hosts, cJSON_CreateString(host));
    save_store();
}

static void handle_server_auth(P2PConn *conn, cJSON *root)
{
    int id = json_int(root, "guild", 0);
    cJSON *guild = guild_find(id);
    const char *secret = guild ? jstr(guild, "secret", "") : "";
    if (!secret[0] || strcmp(secret, jstr(root, "secret", "")) != 0 ||
        conn_granted(conn, id) || conn->grant_count >= 64)
        return;
    conn->grants[conn->grant_count++] = id;
    copy_text(conn->host, sizeof(conn->host), jstr(root, "host", ""));
    server_add_host(guild, conn->host);
    send_server_auth(conn, guild);
    send_guild_sync_to_conn(conn);
    P2PPeer *peer = peer_find_or_add(conn->peer_id);
    if (peer)
        send_history_to_conn(conn, peer);
    g_event_flags |= P2P_EVENT_PRESENCE | P2P_EVENT_CHANNELS;
}


static void dial_servers(void)
{
    cJSON *guild = NULL;
    cJSON_ArrayForEach(guild, ensure_array(g_store, "guilds")) {
        if (!jstr(guild, "secret", "")[0])
            continue;
        cJSON *item = NULL;
        cJSON_ArrayForEach(item, ensure_array(guild, "hosts")) {
            if (!cJSON_IsString(item))
                continue;
            const char *host = item->valuestring;
            P2PConn *found = NULL;
            for (int i = 0; i < P2P_MAX_CONNS && !found; ++i) {
                P2PConn *c = &g_conns[i];
                if (c->used && (strcmp(c->host, host) == 0 ||
                                (c->initiated_by_us && strcmp(c->ip, host) == 0)))
                    found = c;
            }
            if (!found)
                conn_start_outgoing_address(host, P2P_ONION_PORT);
            else if (found->hello_received && found->initiated_by_us &&
                     strcmp(found->ip, host) == 0 &&
                     !conn_granted(found, json_int(guild, "id", 0)))
                send_server_auth(found, guild);
        }
    }
}

static bool random_bytes(unsigned char *out, size_t n)
{
    return e2ee_random_bytes(out, n);
}


static int server_new_id(void)
{
    unsigned char b[4];
    if (!random_bytes(b, sizeof(b)))
        return store_next_id();
    unsigned v = (unsigned)b[0] << 24 | (unsigned)b[1] << 16 |
                 (unsigned)b[2] << 8 | b[3];
    return 100000000 + (int)(v % 1000000000u);
}

static cJSON *server_join(P2PClient *client, const char *payload)
{
    char host[80], secret[33];
    int id = 0;
    if (sscanf(payload, "aroma://server/%79[^/]/%d/%32[0-9a-f]", host, &id,
               secret) != 3 ||
        id < 1 || strlen(secret) != 32 || !strstr(host, ".onion")) {
        set_error(client, "That server invite is not valid.");
        return NULL;
    }
    cJSON *guild = guild_find(id);
    const char *old = guild ? jstr(guild, "secret", "") : "";
    if (guild && (old[0] ? strcmp(old, secret) != 0
                         : jbool(guild, "owner", true))) {
        set_error(client, "This invite clashes with a server you already have.");
        return NULL;
    }
    cJSON *meta = cJSON_CreateObject();
    cJSON_AddNumberToObject(meta, "id", id);
    cJSON_AddStringToObject(meta, "name", guild ? "" : "Joining server");
    guild = guild_ensure_from_meta(meta, id);
    cJSON_Delete(meta);
    if (!guild) {
        set_error(client, "Could not join the server.");
        return NULL;
    }
    jset_str(guild, "secret", secret);
    server_add_host(guild, host);
    save_store();
    g_last_server_dial = 0;
    cJSON *out = cJSON_CreateObject();
    cJSON_AddStringToObject(out, "status", "joining_server");
    return out;
}

static bool is_friend(int user_id);

static bool conn_send_raw_json(P2PConn *conn, const cJSON *obj)
{
    if (!conn || !conn->used || !obj)
        return false;
    char *text = cJSON_PrintUnformatted(obj);
    if (!text)
        return false;
    size_t len = strlen(text);
    bool ok = false;
    if (len <= P2P_LINE_LIMIT) {
        ok = conn_append(conn, text, len) && conn_append(conn, "\n", 1);
        if (ok)
            ok = conn_flush(conn);
    }
    cJSON_free(text);
    return ok;
}

static bool conn_send_json(P2PConn *conn, const cJSON *obj)
{
    if (!conn || !conn->used || !obj)
        return false;
    const char *msg_type = jstr(obj, "type", "");
    if (strcmp(msg_type, "noise") == 0)
        return conn_send_raw_json(conn, obj);
    /* Fail closed: never send application or hello traffic unencrypted. */
    if (!conn->e2ee_ready || !e2ee_noise_is_ready(&conn->noise))
        return false;
    bool needs_rekey = e2ee_noise_needs_rekey(&conn->noise) ||
                       (conn->noise_established_at > 0 &&
                        time(NULL) - conn->noise_established_at >= P2P_NOISE_MAX_AGE_SECS);
    if (needs_rekey && strcmp(msg_type, "noise_rekey") != 0) {
        p2p_log("Noise session reached rekey threshold; signaling peer and rotating");
        cJSON *rk = cJSON_CreateObject();
        if (rk) {
            cJSON_AddStringToObject(rk, "type", "noise_rekey");
            (void)conn_send_json(conn, rk);
            cJSON_Delete(rk);
        }
        conn_close(conn);
        return false;
    }
    int server = msg_guild_id(obj);
    if (server != 0 && (server < 0 || !conn_granted(conn, server)))
        return false;
    char *text = cJSON_PrintUnformatted(obj);
    if (!text)
        return false;
    size_t len = strlen(text);
    if (len > P2P_LINE_LIMIT || len > SIZE_MAX - E2EE_TAG_LEN) {
        e2ee_secure_zero(text, len);
        cJSON_free(text);
        return false;
    }
    size_t ct_cap = len + E2EE_TAG_LEN;
    uint8_t *ct = malloc(ct_cap);
    size_t b64_cap = ((ct_cap + 2) / 3) * 4 + 1;
    char *ct_b64 = malloc(b64_cap);
    size_t ct_len = 0;
    bool ok = false;
    if (ct && ct_b64 &&
        e2ee_noise_encrypt(&conn->noise, (const uint8_t *)text, len,
                           ct, ct_cap, &ct_len) &&
        e2ee_base64_encode(ct, ct_len, ct_b64, b64_cap) > 0) {
        cJSON *env = cJSON_CreateObject();
        if (env) {
            cJSON_AddStringToObject(env, "type", "e2ee");
            cJSON_AddNumberToObject(env, "v", 2);
            cJSON_AddStringToObject(env, "c", ct_b64);
            ok = conn_send_raw_json(conn, env);
            cJSON_Delete(env);
        }
    }
    e2ee_secure_zero(text, len);
    cJSON_free(text);
    if (ct) {
        e2ee_secure_zero(ct, ct_cap);
        free(ct);
    }
    free(ct_b64);
    if (!ok)
        conn_close(conn);
    return ok;
}

static bool conn_send_noise_step(P2PConn *conn, int step,
                                 const uint8_t *data, size_t len)
{
    size_t b64_cap = ((len + 2) / 3) * 4 + 1;
    char *b64 = malloc(b64_cap);
    if (!b64)
        return false;
    if (e2ee_base64_encode(data, len, b64, b64_cap) == 0) {
        free(b64);
        return false;
    }
    cJSON *msg = cJSON_CreateObject();
    if (!msg) {
        free(b64);
        return false;
    }
    cJSON_AddStringToObject(msg, "type", "noise");
    cJSON_AddNumberToObject(msg, "step", step);
    cJSON_AddStringToObject(msg, "data", b64);
    bool ok = conn_send_raw_json(conn, msg);
    cJSON_Delete(msg);
    free(b64);
    return ok;
}

static void conn_send_hello(P2PConn *conn);

static void conn_start_noise(P2PConn *conn)
{
    if (!conn || !conn->used || conn->noise_started)
        return;
    ensure_e2ee_keypair();
    if (!g_e2ee_init) {
        p2p_log("Closing connection: local identity key unavailable");
        conn_close(conn);
        return;
    }
    static const uint8_t prologue[] = "ember-noise-xx-v1";
    if (!e2ee_noise_init(&conn->noise, conn->initiated_by_us, g_e2ee_priv,
                         prologue, sizeof(prologue) - 1)) {
        p2p_log("Noise handshake init failed");
        conn_close(conn);
        return;
    }
    conn->noise_started = true;
    if (conn->initiated_by_us) {
        uint8_t out[1024];
        size_t out_len = 0;
        if (!e2ee_noise_write_msg(&conn->noise, NULL, 0,
                                  out, sizeof(out), &out_len) ||
            !conn_send_noise_step(conn, 1, out, out_len)) {
            e2ee_secure_zero(out, sizeof(out));
            conn_close(conn);
            return;
        }
        e2ee_secure_zero(out, sizeof(out));
    }
}

static void handle_noise_handshake(P2PConn *conn, cJSON *root)
{
    if (!conn || !conn->used || conn->e2ee_ready)
        return;
    if (!conn->noise_started)
        conn_start_noise(conn);
    if (!conn->used || !conn->noise_started)
        return;
    int step = json_int(root, "step", 0);
    int expected_step = conn->initiated_by_us ? 2 : (conn->noise_step == 0 ? 1 : 3);
    if (step != expected_step) {
        p2p_log("SECURITY: out-of-order Noise handshake step; closing connection");
        conn_close(conn);
        return;
    }
    const char *data_b64 = jstr(root, "data", "");
    if (!data_b64[0] || strlen(data_b64) > 8192) {
        conn_close(conn);
        return;
    }
    uint8_t in[6144];
    int in_len = e2ee_base64_decode(data_b64, in, sizeof(in));
    int min_len = (step == 1) ? 32 : (step == 2) ? 96 : 64;
    if (in_len < min_len) {
        e2ee_secure_zero(in, sizeof(in));
        conn_close(conn);
        return;
    }
    if (e2ee_noise_action(&conn->noise) != E2EE_NOISE_READ) {
        e2ee_secure_zero(in, sizeof(in));
        conn_close(conn);
        return;
    }
    bool ok = e2ee_noise_read_msg(&conn->noise, in, (size_t)in_len, NULL, 0, NULL);
    e2ee_secure_zero(in, sizeof(in));
    if (!ok) {
        p2p_log("Noise handshake authentication failed; closing connection");
        conn_close(conn);
        return;
    }
    conn->noise_step = step;
    E2EENoiseAction next = e2ee_noise_action(&conn->noise);
    if (next == E2EE_NOISE_WRITE) {
        uint8_t out[1024];
        size_t out_len = 0;
        int out_step = conn->initiated_by_us ? 3 : 2;
        if (!e2ee_noise_write_msg(&conn->noise, NULL, 0,
                                  out, sizeof(out), &out_len) ||
            !conn_send_noise_step(conn, out_step, out, out_len)) {
            e2ee_secure_zero(out, sizeof(out));
            conn_close(conn);
            return;
        }
        e2ee_secure_zero(out, sizeof(out));
        next = e2ee_noise_action(&conn->noise);
    }
    if (next == E2EE_NOISE_SPLIT) {
        if (!e2ee_noise_split(&conn->noise)) {
            p2p_log("Noise handshake split failed; closing connection");
            conn_close(conn);
            return;
        }
        conn->e2ee_ready = true;
        conn->noise_established_at = time(NULL);
        conn->last_activity = conn->last_recv = conn->noise_established_at;
        conn_send_hello(conn);
    } else if (next == E2EE_NOISE_FAILED) {
        conn_close(conn);
    }
}

static cJSON *make_hello_message(void)
{
    cJSON *obj = cJSON_CreateObject();
    if (!obj)
        return NULL;
    cJSON_AddStringToObject(obj, "type", "hello");
    cJSON_AddNumberToObject(obj, "version", P2P_PROTOCOL_VERSION);
    cJSON_AddStringToObject(obj, "peerId", g_self_peer_id);
    cJSON_AddNumberToObject(obj, "userId", g_self_user_id);
    cJSON_AddStringToObject(obj, "name", g_self_display_name);
    cJSON_AddStringToObject(obj, "displayName", g_self_display_name);
    cJSON_AddStringToObject(obj, "username", g_self_username);
    cJSON_AddStringToObject(obj, "email", g_self_email);
    cJSON_AddStringToObject(obj, "presence", g_self_presence);
    cJSON_AddNumberToObject(obj, "port", g_tcp_port);
    char host[80];
    get_advertised_host(host, sizeof(host));
    cJSON_AddStringToObject(obj, "onion", host);
    cJSON_AddNumberToObject(obj, "voiceChannelId", g_self_voice_channel);
    cJSON_AddStringToObject(obj, "voiceSessionId", g_self_voice_session);
    cJSON_AddBoolToObject(obj, "selfMute", g_self_voice_mute);
    cJSON_AddBoolToObject(obj, "selfDeaf", g_self_voice_deaf);
    cJSON_AddBoolToObject(obj, "video", g_self_voice_video);
    ensure_e2ee_keypair();
    if (g_e2ee_pub_b64[0])
        cJSON_AddStringToObject(obj, "e2eePub", g_e2ee_pub_b64);
    return obj;
}

static void conn_send_hello(P2PConn *conn)
{
    if (!conn || !conn->used || conn->hello_sent)
        return;
    conn->hello_sent = true;
    if (p2p_debug_enabled())
        fprintf(stderr, "[p2p] send hello init=%d fd=%d\n",
                conn->initiated_by_us ? 1 : 0, conn->fd);
    cJSON *hello = make_hello_message();
    if (hello) {
        conn_send_json(conn, hello);
        cJSON_Delete(hello);
    }
}

static P2PConn *conn_find_by_peer(const char *peer_id)
{
    if (!peer_id || !peer_id[0])
        return NULL;
    for (int i = 0; i < P2P_MAX_CONNS; ++i) {
        P2PConn *c = &g_conns[i];
        if (c->used && c->hello_received && !c->connecting &&
            strcmp(c->peer_id, peer_id) == 0)
            return c;
    }
    return NULL;
}


static bool conn_find_pending_to(const char *ip, int port)
{
    int pending = 0;
    time_t now = time(NULL);
    for (int i = 0; i < P2P_MAX_CONNS; ++i) {
        P2PConn *c = &g_conns[i];
        if (c->used && c->initiated_by_us && !c->hello_received &&
            strcmp(c->ip, ip) == 0 && c->port == port) {
            if (now - c->opened_at < 20)
                return true;
            ++pending;
        }
    }
    return pending >= 3;
}

static P2PConn *conn_start_outgoing(P2PPeer *peer)
{
#if defined(__EMSCRIPTEN__)
    (void)peer;
    return NULL;
#else
    if (!peer || !strstr(peer->ip, ".onion") || peer->port <= 0)
        return NULL;
    if (conn_find_by_peer(peer->peer_id) ||
        conn_find_pending_to(peer->ip, peer->port))
        return NULL;
    time_t now = time(NULL);
    if (peer->last_connect_attempt && now - peer->last_connect_attempt < 2)
        return NULL;
    peer->last_connect_attempt = now;

    if (!strstr(peer->ip, ".onion"))
        return NULL;
    int fd = nat_dial(peer->ip, peer->port);
    if (fd < 0)
        return NULL;
    set_nonblocking(fd);

    if (p2p_debug_enabled())
        fprintf(stderr, "[p2p] connect outgoing to %s:%d\n", peer->ip,
                peer->port);
    P2PConn *conn = conn_alloc(fd, peer->ip, peer->port, true);
    if (!conn) {
        close(fd);
        return NULL;
    }
    conn->connecting = false;
    conn_start_noise(conn);
    return conn;
#endif
}

static P2PConn *conn_start_outgoing_address(const char *host, int port)
{
#if defined(__EMSCRIPTEN__)
    (void)host;
    (void)port;
    return NULL;
#else
    if (!host || !strstr(host, ".onion") || port <= 0 || port > 65535 ||
        conn_find_pending_to(host, port))
        return NULL;
    int fd = nat_dial(host, port);
    if (fd < 0)
        return NULL;
    set_nonblocking(fd);
    P2PConn *conn = conn_alloc(fd, host, port, true);
    if (!conn) {
        close(fd);
        return NULL;
    }
    conn->connecting = false;
    conn_start_noise(conn);
    return conn;
#endif
}

static void broadcast_json(const cJSON *obj, const char *except_peer_id)
{
    for (int i = 0; i < P2P_MAX_CONNS; ++i) {
        P2PConn *c = &g_conns[i];
        if (!c->used || !c->hello_received || c->connecting)
            continue;
        if (except_peer_id && strcmp(c->peer_id, except_peer_id) == 0)
            continue;
        conn_send_json(c, obj);
    }
}

static bool send_json_to_peer(const char *peer_id, const cJSON *obj)
{
    P2PConn *c = conn_find_by_peer(peer_id);
    if (!c) {
        if (p2p_debug_enabled())
            fprintf(stderr, "[p2p] no conn for peer %s\n", peer_id);
        return false;
    }
    if (p2p_debug_enabled())
        fprintf(stderr, "[p2p] send to %s type=%s\n", peer_id,
                jstr(obj, "type", "?"));
    return conn_send_json(c, obj);
}

static bool send_json_to_user(int user_id, const cJSON *obj)
{
    P2PPeer *p = peer_find_by_user_id(user_id);
    if (!p)
        return false;
    return send_json_to_peer(p->peer_id, obj);
}


static cJSON *voice_presence_message(void)
{
    cJSON *obj = cJSON_CreateObject();
    if (!obj)
        return NULL;
    cJSON_AddStringToObject(obj, "type", "voice_presence");
    cJSON_AddNumberToObject(obj, "channelId", g_self_voice_channel);
    cJSON_AddStringToObject(obj, "sessionId", g_self_voice_session);
    cJSON_AddBoolToObject(obj, "selfMute", g_self_voice_mute);
    cJSON_AddBoolToObject(obj, "selfDeaf", g_self_voice_deaf);
    cJSON_AddBoolToObject(obj, "video", g_self_voice_video);
    ensure_e2ee_keypair();
    if (g_e2ee_pub_b64[0])
        cJSON_AddStringToObject(obj, "e2eePub", g_e2ee_pub_b64);
    return obj;
}

static void broadcast_voice_presence(void)
{
    cJSON *obj = voice_presence_message();
    if (!obj)
        return;
    broadcast_json(obj, NULL);
    cJSON_Delete(obj);
}

static cJSON *participant_object(int user_id, const char *display_name,
                                 const char *username, const char *session,
                                 bool mute, bool deaf, bool video,
                                 int channel_id)
{
    cJSON *p = cJSON_CreateObject();
    if (!p)
        return NULL;
    cJSON_AddNumberToObject(p, "channelId", channel_id);
    int guild_id = 0;
    bool is_dm = false;
    cJSON *channel = channel_find_any(channel_id, &is_dm, NULL);
    if (channel && !is_dm)
        guild_id = json_int(channel, "guildId", 0);
    cJSON_AddNumberToObject(p, "guildId", guild_id);
    cJSON_AddNumberToObject(p, "userId", user_id);
    cJSON_AddStringToObject(p, "sessionId", session ? session : "");
    cJSON_AddBoolToObject(p, "selfMute", mute);
    cJSON_AddBoolToObject(p, "selfDeaf", deaf);
    cJSON_AddBoolToObject(p, "video", video);
    cJSON_AddBoolToObject(p, "screenShare", false);
    cJSON *user = cJSON_CreateObject();
    if (user) {
        cJSON_AddNumberToObject(user, "id", user_id);
        cJSON_AddStringToObject(user, "displayName",
                                display_name ? display_name : "Guest");
        cJSON_AddStringToObject(user, "username", username ? username : "");
        cJSON_AddStringToObject(user, "presence", "online");
        cJSON_AddItemToObject(p, "user", user);
    }
    return p;
}

static cJSON *friend_entry_find(cJSON *array, int user_id);
static char g_call_from[64];
static int g_call_channel;
static int g_new_friends[8], g_new_friend_count;

int p2p_call_channel(void) { return g_call_channel; }

int p2p_take_new_friend(void)
{
    return g_new_friend_count > 0 ? g_new_friends[--g_new_friend_count] : 0;
}


static void dm_set_hidden(int user_id, bool hidden)
{
    cJSON *dm = dm_find_by_user_id(user_id);
    if (!dm)
        return;
    cJSON_DeleteItemFromObjectCaseSensitive(dm, "hidden");
    if (hidden)
        cJSON_AddTrueToObject(dm, "hidden");
    g_store_dirty = true;
    g_event_flags |= P2P_EVENT_CHANNELS;
}


static cJSON *blocked_entry_find(int user_id)
{
    if (user_id < 1)
        return NULL;
    cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, ensure_array(g_store, "blocked"))
        if (json_int(entry, "id", 0) == user_id)
            return entry;
    return NULL;
}

static bool blocked_user_id(int user_id)
{
    return blocked_entry_find(user_id) != NULL;
}

static bool conn_is_blocked(const P2PConn *conn)
{
    return conn && blocked_user_id(conn->user_id);
}

static bool is_friend(int user_id)
{
    return user_id > 0 &&
           friend_entry_find(ensure_array(g_store, "friends"), user_id) != NULL;
}

static int g_invite_channel;
static time_t g_invite_at;
static void dial_friends(void);

static void invite_friends_to_call(int channel_id)
{
    cJSON *invite = cJSON_CreateObject();
    if (!invite)
        return;
    cJSON_AddStringToObject(invite, "type", "call_invite");
    cJSON_AddNumberToObject(invite, "channelId", channel_id);
    cJSON_AddStringToObject(invite, "name", g_self_display_name);
    for (int i = 0; i < P2P_MAX_CONNS; ++i) {
        P2PConn *c = &g_conns[i];
        cJSON *dm = dm_find(channel_id);
        if (c->used && c->hello_received && !c->connecting &&
            is_friend(c->user_id) &&
            (!dm || c->user_id == json_int(dm, "peerUserId", 0)))
            conn_send_json(c, invite);
    }
    cJSON_Delete(invite);
    g_invite_channel = channel_id;
    g_invite_at = time(NULL);
    dial_friends();
}

void p2p_decline_call(int channel_id)
{
    cJSON *dm = dm_find(channel_id);
    cJSON *msg = dm ? cJSON_CreateObject() : NULL;
    if (!msg)
        return;
    cJSON_AddStringToObject(msg, "type", "call_decline");
    cJSON_AddNumberToObject(msg, "channelId", channel_id);
    for (int i = 0; i < P2P_MAX_CONNS; ++i) {
        P2PConn *c = &g_conns[i];
        if (c->used && c->hello_received && !c->connecting &&
            c->user_id == json_int(dm, "peerUserId", 0))
            conn_send_json(c, msg);
    }
    cJSON_Delete(msg);
}

static void handle_call_decline(P2PConn *conn, cJSON *root)
{
    int channel_id = json_int(root, "channelId", 0);
    cJSON *dm = dm_find(channel_id);
    if (conn && dm && is_friend(conn->user_id) &&
        conn->user_id == json_int(dm, "peerUserId", 0) &&
        (g_self_voice_channel == channel_id || g_call_channel == channel_id)) {
        if (g_call_channel == channel_id) {
            g_call_from[0] = '\0';
            g_call_channel = 0;
        }
        g_event_flags |= P2P_EVENT_DECLINED;
    }
}

static void handle_call_invite(P2PConn *conn, cJSON *root)
{
    int channel_id = json_int(root, "channelId", 0);
    if (!conn || !is_friend(conn->user_id) || channel_id < 1 ||
        g_self_voice_channel == channel_id)
        return;
    copy_text(g_call_from, sizeof(g_call_from), jstr(root, "name", "A friend"));
    g_call_channel = channel_id;
    g_event_flags |= P2P_EVENT_CALL;
}

bool p2p_take_call(char *name, size_t name_size)
{
    if (!name || name_size == 0 || !g_call_from[0])
        return false;
    copy_text(name, name_size, g_call_from);
    g_call_from[0] = '\0';
    return true;
}

static cJSON *voice_participants_array(int channel_id)
{
    cJSON *arr = cJSON_CreateArray();
    if (!arr)
        return NULL;
    if (channel_id > 0 && g_self_voice_channel == channel_id) {
        cJSON *self = participant_object(
            g_self_user_id, g_self_display_name, g_self_username,
            g_self_voice_session, g_self_voice_mute, g_self_voice_deaf,
            g_self_voice_video, channel_id);
        if (self)
            cJSON_AddItemToArray(arr, self);
    }
    for (int i = 0; i < P2P_MAX_PEERS; ++i) {
        P2PPeer *peer = &g_peers[i];
        if (!peer_is_online(peer) || peer->voice_channel_id != channel_id ||
            peer->user_id < 1 || peer->user_id == g_self_user_id ||
            !is_friend(peer->user_id))
            continue;
        cJSON *p = participant_object(
            peer->user_id, peer->display_name, peer->username,
            peer->voice_session_id, peer->self_mute, peer->self_deaf,
            peer->video, channel_id);
        if (p)
            cJSON_AddItemToArray(arr, p);
    }
    return arr;
}


static void incoming_signal_push(const char *text)
{
    if (!text || !text[0])
        return;
    if (g_incoming_signal_count >= P2P_MAX_INCOMING_SIGNALS) {
        char *old = g_incoming_signals[g_incoming_signal_head];
        free(old);
        g_incoming_signals[g_incoming_signal_head] = NULL;
        g_incoming_signal_head =
            (g_incoming_signal_head + 1) % P2P_MAX_INCOMING_SIGNALS;
        --g_incoming_signal_count;
    }
    int slot =
        (g_incoming_signal_head + g_incoming_signal_count) %
        P2P_MAX_INCOMING_SIGNALS;
    g_incoming_signals[slot] = strdup(text);
    if (g_incoming_signals[slot])
        ++g_incoming_signal_count;
}

static char *incoming_signal_pop(void)
{
    if (g_incoming_signal_count <= 0)
        return NULL;
    char *text = g_incoming_signals[g_incoming_signal_head];
    g_incoming_signals[g_incoming_signal_head] = NULL;
    g_incoming_signal_head =
        (g_incoming_signal_head + 1) % P2P_MAX_INCOMING_SIGNALS;
    --g_incoming_signal_count;
    return text;
}

static void pending_signal_queue(int target_user_id, const char *target_peer_id,
                                 const char *payload)
{
    if (!payload || !payload[0])
        return;
    P2PPendingSignal *slot = NULL;
    for (int i = 0; i < P2P_MAX_PENDING_SIGNALS; ++i) {
        if (!g_pending_signals[i].used) {
            slot = &g_pending_signals[i];
            break;
        }
    }
    if (!slot) {
        time_t oldest = 0;
        for (int i = 0; i < P2P_MAX_PENDING_SIGNALS; ++i) {
            if (!slot || g_pending_signals[i].created_at < oldest) {
                slot = &g_pending_signals[i];
                oldest = slot->created_at;
            }
        }
    }
    if (!slot)
        return;
    free(slot->payload);
    memset(slot, 0, sizeof(*slot));
    slot->used = true;
    slot->target_user_id = target_user_id;
    copy_text(slot->target_peer_id, sizeof(slot->target_peer_id),
              target_peer_id ? target_peer_id : "");
    slot->payload = strdup(payload);
    slot->created_at = time(NULL);
}


static int dm_channel_id_for_peers(const char *a, const char *b)
{
    if (!a)
        a = "";
    if (!b)
        b = "";
    const char *first = strcmp(a, b) <= 0 ? a : b;
    const char *second = strcmp(a, b) <= 0 ? b : a;
    uint64_t hash = 1469598103934665603ULL;
    for (const unsigned char *p = (const unsigned char *)first; *p; ++p) {
        hash ^= *p;
        hash *= 1099511628211ULL;
    }
    hash ^= 0x1f;
    hash *= 1099511628211ULL;
    for (const unsigned char *p = (const unsigned char *)second; *p; ++p) {
        hash ^= *p;
        hash *= 1099511628211ULL;
    }
    return 100000000 + (int)(hash % 900000000ULL);
}

static cJSON *dm_meta_payload(cJSON *dm)
{
    cJSON *out = cJSON_CreateObject();
    if (!out || !dm)
        return out;
    cJSON_AddNumberToObject(out, "id", json_int(dm, "id", 0));
    cJSON_AddStringToObject(out, "kind", jstr(dm, "kind", "dm"));
    cJSON_AddStringToObject(out, "name", jstr(dm, "name", "Direct message"));
    cJSON_AddStringToObject(out, "peerPeerId", jstr(dm, "peerPeerId", ""));
    cJSON_AddNumberToObject(out, "peerUserId", json_int(dm, "peerUserId", 0));
    cJSON_AddStringToObject(out, "peerName", jstr(dm, "peerName", ""));
    cJSON_AddStringToObject(out, "peerUsername",
                            jstr(dm, "peerUsername", ""));
    cJSON *recipients =
        cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(dm, "recipients"),
                        true);
    cJSON_AddItemToObject(out, "recipients",
                          recipients ? recipients : cJSON_CreateArray());
    return out;
}

static cJSON *dm_ensure(const char *peer_id, int peer_user_id,
                        const char *name, const char *username)
{
    if (!peer_id || !peer_id[0] || peer_user_id < 1)
        return NULL;
    cJSON *dm = dm_find_by_peer(peer_id);
    if (!dm)
        dm = dm_find_by_user_id(peer_user_id);
    if (!dm) {
        dm = cJSON_CreateObject();
        if (!dm)
            return NULL;
        int id = dm_channel_id_for_peers(g_self_peer_id, peer_id);
        cJSON_AddNumberToObject(dm, "id", id);
        cJSON_AddStringToObject(dm, "kind", "dm");
        cJSON_AddStringToObject(dm, "name",
                                name && name[0] ? name : "Direct message");
        cJSON_AddNumberToObject(dm, "position", 0);
        cJSON_AddStringToObject(dm, "peerPeerId", peer_id);
        cJSON_AddNumberToObject(dm, "peerUserId", peer_user_id);
        cJSON_AddStringToObject(dm, "peerName", name ? name : "");
        cJSON_AddStringToObject(dm, "peerUsername", username ? username : "");
        cJSON_AddStringToObject(dm, "peerPresence", "offline");
        cJSON_AddNumberToObject(dm, "lastReadMessageId", 0);
        cJSON_AddNumberToObject(dm, "peerLastReadMessageId", 0);
        cJSON_AddArrayToObject(dm, "recipients");
        cJSON_AddArrayToObject(dm, "messages");
        cJSON *dms = ensure_array(g_store, "dms");
        if (dms)
            cJSON_AddItemToArray(dms, dm);
    }
    if (name && name[0])
        jset_str(dm, "name", name);
    if (username && username[0])
        jset_str(dm, "peerUsername", username);
    jset_str(dm, "peerPeerId", peer_id);
    jset_int(dm, "peerUserId", peer_user_id);
    jset_str(dm, "peerName", name ? name : jstr(dm, "peerName", ""));
    cJSON *recipients = ensure_array(dm, "recipients");
    if (recipients) {
        cJSON *recipient = cJSON_CreateObject();
        if (recipient) {
            cJSON_AddNumberToObject(recipient, "id", peer_user_id);
            cJSON_AddStringToObject(recipient, "displayName",
                                    name && name[0] ? name : "Peer");
            cJSON_AddStringToObject(recipient, "username",
                                    username ? username : "");
            cJSON_AddStringToObject(recipient, "presence", "online");
            cJSON_DeleteItemFromArray(recipients, 0);
            cJSON_AddItemToArray(recipients, recipient);
        }
    }
    g_store_dirty = true;
    return dm;
}

static cJSON *dm_ensure_from_meta(const cJSON *meta, const char *peer_id,
                                  int user_id)
{
    (void)meta; /* the id is derived from both peer ids, never taken remotely */
    if (!peer_id || !peer_id[0] || user_id < 1)
        return NULL;
    P2PPeer *peer = peer_find_by_id(peer_id);
    const char *name = peer && peer->display_name[0] ? peer->display_name : "";
    const char *username = peer ? peer->username : "";
    cJSON *dm = dm_find_by_peer(peer_id);
    if (dm && json_int(dm, "peerUserId", 0) == user_id)
        return dm;
    return dm_ensure(peer_id, user_id, name, username);
}

static cJSON *guild_ensure_from_meta(const cJSON *meta, int fallback_id)
{
    int id = meta ? json_int(meta, "id", fallback_id) : fallback_id;
    if (id < 1)
        return NULL;
    cJSON *guild = guild_find(id);
    /* There is no edit feature, so later changes from members are ignored;
     * only a new or placeholder entry takes remote details. */
    bool fill = !guild || !strcmp(jstr(guild, "name", ""), "Joining server") ||
                !strcmp(jstr(guild, "name", ""), "Server");
    if (!guild) {
        guild = cJSON_CreateObject();
        if (!guild)
            return NULL;
        cJSON_AddNumberToObject(guild, "id", id);
        cJSON_AddStringToObject(guild, "name",
                                meta ? jstr(meta, "name", "Server") : "Server");
        cJSON_AddStringToObject(guild, "description", "");
        cJSON_AddStringToObject(guild, "iconColor", "#FFB68C");
        cJSON_AddNumberToObject(guild, "permissions", 31);
        cJSON_AddBoolToObject(guild, "discoverable", true);
        cJSON_AddBoolToObject(guild, "owner", false);
        cJSON_AddArrayToObject(guild, "channels");
        cJSON *guilds = ensure_array(g_store, "guilds");
        if (guilds)
            cJSON_AddItemToArray(guilds, guild);
    }
    if (meta && fill) {
        if (jstr(meta, "name", "")[0])
            jset_str(guild, "name", jstr(meta, "name", ""));
        if (cJSON_GetObjectItemCaseSensitive(meta, "description"))
            jset_str(guild, "description", jstr(meta, "description", ""));
        if (jstr(meta, "iconColor", "")[0])
            jset_str(guild, "iconColor", jstr(meta, "iconColor", "#FFB68C"));
        if (cJSON_GetObjectItemCaseSensitive(meta, "permissions"))
            jset_int(guild, "permissions", json_int(meta, "permissions", 31));
        if (cJSON_GetObjectItemCaseSensitive(meta, "discoverable"))
            jset_bool(guild, "discoverable", jbool(meta, "discoverable", true));
        if (cJSON_GetObjectItemCaseSensitive(meta, "owner"))
            jset_bool(guild, "owner", jbool(guild, "owner", false) ||
                                             jbool(meta, "owner", false));
    }
    return guild;
}

static cJSON *channel_ensure_from_meta(cJSON *guild, const cJSON *meta,
                                       int fallback_id)
{
    if (!guild)
        return NULL;
    int id = meta ? json_int(meta, "id", fallback_id) : fallback_id;
    if (id < 1)
        return NULL;
    cJSON *channels = ensure_array(guild, "channels");
    cJSON *channel = guild_channel_find(guild, id);
    bool fill = !channel || !strcmp(jstr(channel, "name", ""), "channel");
    if (!channel) {
        channel = cJSON_CreateObject();
        if (!channel)
            return NULL;
        cJSON_AddNumberToObject(channel, "id", id);
        cJSON_AddNumberToObject(channel, "guildId", json_int(guild, "id", 0));
        cJSON_AddStringToObject(channel, "name",
                                meta ? jstr(meta, "name", "channel") : "channel");
        cJSON_AddStringToObject(channel, "topic", "");
        cJSON_AddStringToObject(channel, "kind", "text");
        cJSON_AddStringToObject(channel, "category", "");
        cJSON_AddNumberToObject(channel, "position", 0);
        cJSON_AddNumberToObject(channel, "lastReadMessageId", 0);
        cJSON_AddArrayToObject(channel, "messages");
        if (channels)
            cJSON_AddItemToArray(channels, channel);
    }
    if (meta && fill) {
        if (jstr(meta, "name", "")[0])
            jset_str(channel, "name", jstr(meta, "name", "channel"));
        if (cJSON_GetObjectItemCaseSensitive(meta, "topic"))
            jset_str(channel, "topic", jstr(meta, "topic", ""));
        if (jstr(meta, "kind", "")[0])
            jset_str(channel, "kind", jstr(meta, "kind", "text"));
        if (cJSON_GetObjectItemCaseSensitive(meta, "category"))
            jset_str(channel, "category", jstr(meta, "category", ""));
        if (cJSON_GetObjectItemCaseSensitive(meta, "position"))
            jset_int(channel, "position", json_int(meta, "position", 0));
    }
    g_store_dirty = true;
    return channel;
}

static void merge_guild_sync(cJSON *incoming)
{
    if (!incoming || !cJSON_IsObject(incoming))
        return;
    int id = json_int(incoming, "id", 0);
    if (id < 1)
        return;
    bool existed = guild_find(id) != NULL;
    cJSON *guild = guild_ensure_from_meta(incoming, id);
    if (!guild)
        return;
    const cJSON *channels =
        cJSON_GetObjectItemCaseSensitive(incoming, "channels");
    if (cJSON_IsArray(channels)) {
        cJSON *channel = NULL;
        cJSON_ArrayForEach(channel, channels) {
            int cid = json_int(channel, "id", 0);
            if (cid < 1)
                continue;
            bool had = guild_channel_find(guild, cid) != NULL;
            channel_ensure_from_meta(guild, channel, cid);
            if (!had)
                g_event_flags |= P2P_EVENT_CHANNELS;
        }
    }
    if (!existed)
        g_event_flags |= P2P_EVENT_CHANNELS;
    g_store_dirty = true;
}

static void send_guild_sync_to_conn(P2PConn *conn)
{
    cJSON *guilds = ensure_array(g_store, "guilds");
    cJSON *guild = NULL;
    cJSON_ArrayForEach(guild, guilds) {
        cJSON *payload = guild_payload(guild);
        if (!payload)
            continue;
        cJSON *msg = cJSON_CreateObject();
        if (msg) {
            cJSON_AddStringToObject(msg, "type", "guild_sync");
            cJSON_AddItemToObject(msg, "guild", payload);
            conn_send_json(conn, msg);
            cJSON_Delete(msg);
        } else {
            cJSON_Delete(payload);
        }
    }
}


static void trim_voice(cJSON *messages)
{
    size_t used = 0;
    for (int i = cJSON_GetArraySize(messages) - 1; i >= 0; --i) {
        cJSON *m = cJSON_GetArrayItem(messages, i);
        used += strlen(jstr(m, "voice", ""));
        if (used > 2 * 1024 * 1024)
            cJSON_DeleteItemFromObjectCaseSensitive(m, "voice");
    }
}


#define SYNC_BATCH_BYTES (512 * 1024)
static void send_history_batches(P2PConn *conn, const cJSON *head, cJSON *channel)
{
    cJSON *messages = channel_messages(channel);
    cJSON *deleted = cJSON_GetObjectItemCaseSensitive(channel, "deleted");
    int count = cJSON_GetArraySize(messages);
    bool first = cJSON_GetArraySize(deleted) > 0;
    if (count <= 0 && !first)
        return;
    cJSON *slice = cJSON_CreateArray();
    for (int i = count > 200 ? count - 200 : 0; i < count; ++i)
        cJSON_AddItemToArray(
            slice, cJSON_Duplicate(cJSON_GetArrayItem(messages, i), true));
    trim_voice(slice);
    while (conn->used && (first || slice->child)) {
        cJSON *msg = cJSON_Duplicate(head, true);
        if (!msg)
            break;
        if (first)
            cJSON_AddItemToObject(msg, "deleted", cJSON_Duplicate(deleted, true));
        first = false;
        cJSON *batch = cJSON_AddArrayToObject(msg, "messages");
        size_t bytes = 0;
        while (slice->child && bytes < SYNC_BATCH_BYTES) {
            cJSON *m = cJSON_DetachItemViaPointer(slice, slice->child);
            char *text = cJSON_PrintUnformatted(m);
            bytes += text ? strlen(text) : 0;
            cJSON_free(text);
            cJSON_AddItemToArray(batch, m);
        }
        if (!conn_send_json(conn, msg))
            p2p_log("Could not queue chat history; it retries on reconnect");
        cJSON_Delete(msg);
    }
    cJSON_Delete(slice);
}

static void send_history_to_conn(P2PConn *conn, P2PPeer *peer)
{
    if (!conn || !peer)
        return;
    cJSON *guilds = ensure_array(g_store, "guilds");
    cJSON *guild = NULL;
    cJSON_ArrayForEach(guild, guilds) {
        cJSON *guild_meta = cJSON_CreateObject();
        if (!guild_meta)
            continue;
        cJSON_AddNumberToObject(guild_meta, "id", json_int(guild, "id", 0));
        cJSON_AddStringToObject(guild_meta, "name", jstr(guild, "name", ""));
        cJSON_AddStringToObject(guild_meta, "description",
                                jstr(guild, "description", ""));
        cJSON_AddStringToObject(guild_meta, "iconColor",
                                jstr(guild, "iconColor", "#FFB68C"));
        cJSON_AddNumberToObject(guild_meta, "permissions",
                                json_int(guild, "permissions", 31));
        cJSON_AddBoolToObject(guild_meta, "discoverable",
                              jbool(guild, "discoverable", true));
        cJSON_AddBoolToObject(guild_meta, "owner", jbool(guild, "owner", true));
        cJSON *channels = cJSON_GetObjectItemCaseSensitive(guild, "channels");
        cJSON *channel = NULL;
        cJSON_ArrayForEach(channel, channels) {
            cJSON *msg = cJSON_CreateObject();
            if (!msg)
                continue;
            cJSON_AddStringToObject(msg, "type", "history_sync");
            cJSON_AddNumberToObject(msg, "channelId", json_int(channel, "id", 0));
            cJSON_AddNumberToObject(msg, "guildId", json_int(guild, "id", 0));
            cJSON_AddBoolToObject(msg, "direct", false);
            cJSON_AddItemToObject(msg, "guild", cJSON_Duplicate(guild_meta, true));
            cJSON *chmeta = cJSON_CreateObject();
            if (chmeta) {
                cJSON_AddNumberToObject(chmeta, "id", json_int(channel, "id", 0));
                cJSON_AddStringToObject(chmeta, "name",
                                        jstr(channel, "name", "channel"));
                cJSON_AddStringToObject(chmeta, "topic",
                                        jstr(channel, "topic", ""));
                cJSON_AddStringToObject(chmeta, "kind",
                                        jstr(channel, "kind", "text"));
                cJSON_AddStringToObject(chmeta, "category",
                                        jstr(channel, "category", ""));
                cJSON_AddNumberToObject(chmeta, "position",
                                        json_int(channel, "position", 0));
                cJSON_AddItemToObject(msg, "channel", chmeta);
            }
            send_history_batches(conn, msg, channel);
            cJSON_Delete(msg);
        }
        cJSON_Delete(guild_meta);
    }

    cJSON *dms = ensure_array(g_store, "dms");
    cJSON *dm = NULL;
    cJSON_ArrayForEach(dm, dms) {
        if (strcmp(jstr(dm, "peerPeerId", ""), peer->peer_id) != 0 &&
            json_int(dm, "peerUserId", 0) != peer->user_id)
            continue;
        cJSON *msg = cJSON_CreateObject();
        if (!msg)
            continue;
        cJSON_AddStringToObject(msg, "type", "history_sync");
        cJSON_AddNumberToObject(msg, "channelId", json_int(dm, "id", 0));
        cJSON_AddBoolToObject(msg, "direct", true);
        cJSON_AddItemToObject(msg, "dm", dm_meta_payload(dm));
        send_history_batches(conn, msg, dm);
        cJSON_Delete(msg);
    }
}


static cJSON *friend_entry_find(cJSON *array, int user_id)
{
    if (!cJSON_IsArray(array))
        return NULL;
    cJSON *item = NULL;
    cJSON_ArrayForEach(item, array) {
        if (json_int(item, "id", 0) == user_id)
            return item;
    }
    return NULL;
}

static cJSON *request_find_user(cJSON *array, int user_id)
{
    cJSON *item = NULL;
    cJSON_ArrayForEach(item, array)
        if (json_int(cJSON_GetObjectItemCaseSensitive(item, "user"), "id", 0) == user_id)
            return item;
    return NULL;
}

static cJSON *request_find(cJSON *array, int request_id)
{
    if (!cJSON_IsArray(array))
        return NULL;
    cJSON *item = NULL;
    cJSON_ArrayForEach(item, array) {
        if (json_int(item, "id", 0) == request_id)
            return item;
    }
    return NULL;
}

static const char *presence_for_user(int user_id, const char *peer_id)
{
    P2PPeer *peer = NULL;
    if (peer_id && peer_id[0])
        peer = peer_find_by_id(peer_id);
    if (!peer && user_id > 0)
        peer = peer_find_by_user_id(user_id);
    if (peer_is_online(peer))
        return peer->presence[0] ? peer->presence : "online";
    return "offline";
}

static cJSON *friend_user_copy(const cJSON *stored)
{
    if (!stored || !cJSON_IsObject(stored))
        return NULL;
    cJSON *out = cJSON_CreateObject();
    if (!out)
        return NULL;
    int uid = json_int(stored, "id", 0);
    const char *peer_id = jstr(stored, "peerId", "");
    cJSON_AddNumberToObject(out, "id", uid);
    cJSON_AddStringToObject(out, "displayName",
                            jstr(stored, "displayName", "User"));
    cJSON_AddStringToObject(out, "username", jstr(stored, "username", ""));
    cJSON_AddStringToObject(out, "presence",
                            presence_for_user(uid, peer_id));
    if (peer_id[0])
        cJSON_AddStringToObject(out, "peerId", peer_id);
    return out;
}

static cJSON *friend_entry_from_peer_obj(const cJSON *peer_obj, int request_id)
{
    if (!peer_obj || !cJSON_IsObject(peer_obj))
        return NULL;
    cJSON *entry = cJSON_CreateObject();
    if (!entry)
        return NULL;
    int uid = json_int(peer_obj, "id", 0);
    cJSON_AddNumberToObject(entry, "id", uid);
    cJSON_AddStringToObject(entry, "displayName",
                            jstr(peer_obj, "displayName", "User"));
    cJSON_AddStringToObject(entry, "username", jstr(peer_obj, "username", ""));
    cJSON_AddStringToObject(entry, "presence",
                            jstr(peer_obj, "presence", "online"));
    const char *peer_id = jstr(peer_obj, "peerId", "");
    if (peer_id[0])
        cJSON_AddStringToObject(entry, "peerId", peer_id);
    if (request_id > 0) {
        cJSON *wrap = cJSON_CreateObject();
        if (!wrap) {
            cJSON_Delete(entry);
            return NULL;
        }
        cJSON_AddNumberToObject(wrap, "id", request_id);
        cJSON_AddStringToObject(wrap, "createdAt", "");
        cJSON_AddItemToObject(wrap, "user", entry);
        return wrap;
    }
    return entry;
}

static void friend_add_from_user(cJSON *user)
{
    if (!user)
        return;
    int uid = json_int(user, "id", 0);
    if (uid < 1 || uid == g_self_user_id)
        return;
    cJSON *friends = ensure_array(g_store, "friends");
    if (!friends)
        return;
    cJSON *existing = friend_entry_find(friends, uid);
    if (existing) {
        if (jstr(user, "peerId", "")[0])
            jset_str(existing, "peerId", jstr(user, "peerId", ""));
        if (jstr(user, "displayName", "")[0])
            jset_str(existing, "displayName", jstr(user, "displayName", ""));
        if (jstr(user, "username", "")[0])
            jset_str(existing, "username", jstr(user, "username", ""));
    } else {
        cJSON *copy = cJSON_Duplicate(user, true);
        if (copy)
            cJSON_AddItemToArray(friends, copy);

        if (dm_ensure(jstr(user, "peerId", ""), uid,
                      jstr(user, "displayName", ""),
                      jstr(user, "username", ""))) {
            dm_set_hidden(uid, false);
            if (g_new_friend_count < 8)
                g_new_friends[g_new_friend_count++] = uid;
        }
    }
    g_store_dirty = true;
    g_event_flags |= P2P_EVENT_FRIENDS;
}


static void handle_friend_request(P2PConn *conn, cJSON *msg);
static void handle_friend_accept(P2PConn *conn, cJSON *msg);
static void handle_friend_decline(P2PConn *conn, cJSON *msg);
static void handle_friend_cancel(P2PConn *conn, cJSON *msg);
static void handle_friend_remove(P2PConn *conn, cJSON *msg);
static void send_pending_friend_requests_to_conn(P2PConn *conn);


static int g_mention_channel;
static char g_mention_sender[64], g_mention_text[160];

static bool mentions_name(const char *text, const char *name)
{
    size_t len = name ? strlen(name) : 0;
    for (const char *at = len ? strchr(text, '@') : NULL; at;
         at = strchr(at + 1, '@')) {
        if (at > text && isalnum((unsigned char)at[-1]))
            continue;
        if (strncasecmp(at + 1, name, len) == 0 &&
            !isalnum((unsigned char)at[1 + len]) && at[1 + len] != '_')
            return true;
    }
    return false;
}

bool p2p_text_mentions(const char *text)
{
    return text && (mentions_name(text, g_self_display_name) ||
                    mentions_name(text, g_self_username) ||
                    mentions_name(text, "everyone"));
}

bool p2p_take_mention(int *channel_id, char *sender, size_t sender_size,
                      char *text, size_t text_size)
{
    if (!g_mention_channel)
        return false;
    *channel_id = g_mention_channel;
    copy_text(sender, sender_size, g_mention_sender);
    copy_text(text, text_size, g_mention_text);
    g_mention_channel = 0;
    return true;
}

/* Identity always comes from the authenticated connection, never from a
 * payload field. */
static bool entry_is_conn(const cJSON *user, const P2PConn *conn)
{
    return user && json_int(user, "id", 0) == conn->user_id &&
           strcmp(jstr(user, "peerId", ""), conn->peer_id) == 0;
}

static bool conn_is_friend(const P2PConn *conn)
{
    cJSON *item = NULL;
    cJSON_ArrayForEach(item, ensure_array(g_store, "friends"))
        if (entry_is_conn(item, conn))
            return true;
    return false;
}

/* A friend, or someone we already have a conversation with. */
static bool conn_may_dm(const P2PConn *conn)
{
    if (conn_is_friend(conn))
        return true;
    cJSON *dm = dm_find_by_peer(conn->peer_id);
    return dm && json_int(dm, "peerUserId", 0) == conn->user_id;
}

/* Pending friend request (incoming or outgoing) belonging to this peer. */
static cJSON *request_of_conn(cJSON *array, const P2PConn *conn)
{
    cJSON *item = NULL;
    cJSON_ArrayForEach(item, array)
        if (entry_is_conn(cJSON_GetObjectItemCaseSensitive(item, "user"), conn))
            return item;
    return NULL;
}

/* Reject a message not authored by this peer, and replace the display fields
 * with what this peer announced about itself. */
static bool bind_author(const P2PConn *conn, cJSON *msg)
{
    if (!conn || json_int(msg, "senderId", 0) != conn->user_id)
        return false;
    P2PPeer *peer = peer_find_by_id(conn->peer_id);
    const char *name = peer && peer->display_name[0] ? peer->display_name : "Peer";
    cJSON *author = cJSON_CreateObject();
    if (!author)
        return false;
    cJSON_AddNumberToObject(author, "id", conn->user_id);
    cJSON_AddStringToObject(author, "displayName", name);
    cJSON_AddStringToObject(author, "username", peer ? peer->username : "");
    cJSON_DeleteItemFromObjectCaseSensitive(msg, "author");
    cJSON_DeleteItemFromObjectCaseSensitive(msg, "senderName");
    cJSON_AddItemToObject(msg, "author", author);
    return true;
}

static void handle_chat_message(P2PConn *conn, cJSON *root)
{
    int channel_id = json_int(root, "channelId", 0);
    bool direct = jbool(root, "direct", false);
    const cJSON *message = cJSON_GetObjectItemCaseSensitive(root, "message");
    if (channel_id < 1 || !cJSON_IsObject(message))
        return;
    cJSON *channel = NULL;
    if (!conn || json_int(message, "senderId", 0) != conn->user_id)
        return;
    if (direct) {
        if (!conn_may_dm(conn))
            return;
        channel = dm_ensure_from_meta(NULL, conn->peer_id, conn->user_id);
    } else {
        int guild_id = json_int(root, "guildId", 0);
        const cJSON *guild_meta =
            cJSON_GetObjectItemCaseSensitive(root, "guild");
        const cJSON *channel_meta =
            cJSON_GetObjectItemCaseSensitive(root, "channel");
        if (guild_id < 1 && cJSON_IsObject(guild_meta))
            guild_id = json_int(guild_meta, "id", 0);
        if (guild_id <= LEGACY_GUILD_ID)
            return;
        cJSON *guild = guild_ensure_from_meta(guild_meta, guild_id);
        if (!guild)
            guild = guild_find(guild_id);
        channel = channel_ensure_from_meta(guild, channel_meta, channel_id);
    }
    if (!channel)
        return;
    cJSON *copy = cJSON_Duplicate(message, true);
    if (!copy || !bind_author(conn, copy)) {
        cJSON_Delete(copy);
        return;
    }
    if (message_insert(channel, copy)) {
        message = copy; /* notifications must use the sanitised author */

        const char *text = jstr(message, "content", "");
        if (json_int(message, "senderId", 0) != g_self_user_id &&
            p2p_text_mentions(text)) {
            const cJSON *author =
                cJSON_GetObjectItemCaseSensitive(message, "author");
            g_mention_channel = json_int(channel, "id", channel_id);
            copy_text(g_mention_sender, sizeof(g_mention_sender),
                      jstr(author, "displayName",
                           jstr(message, "senderName", "Someone")));
            copy_text(g_mention_text, sizeof(g_mention_text), text);
            g_event_flags |= P2P_EVENT_MENTION;
        }
        g_event_flags |= P2P_EVENT_MESSAGES | P2P_EVENT_CHANNELS;
        save_store();
    }
}

static void handle_chat_update(P2PConn *conn, cJSON *root)
{
    int channel_id = json_int(root, "channelId", 0);
    const cJSON *message = cJSON_GetObjectItemCaseSensitive(root, "message");
    if (!message || !cJSON_IsObject(message))
        return;
    int id = json_int(message, "id", 0);
    cJSON *channel = channel_find_any(channel_id, NULL, NULL);
    if (!channel)
        return;
    cJSON *messages = channel_messages(channel);
    int idx = -1;
    cJSON *old = message_find_by(messages, id, conn->user_id, &idx);
    if (!old ||
        json_int(message, "senderId", 0) != conn->user_id)
        return;
    cJSON *copy = cJSON_Duplicate(message, true);
    if (!copy || !bind_author(conn, copy)) {
        cJSON_Delete(copy);
        return;
    }
    if (idx >= 0)
        cJSON_ReplaceItemInArray(messages, idx, copy);
    g_event_flags |= P2P_EVENT_MESSAGES | P2P_EVENT_CHANNELS;
    save_store();
}

static void handle_chat_delete(P2PConn *conn, cJSON *root)
{
    int channel_id = json_int(root, "channelId", 0);
    int message_id = json_int(root, "messageId", 0);
    if (message_id < 1)
        return;
    cJSON *channel = channel_find_any(channel_id, NULL, NULL);
    if (!channel)
        return;
    message_delete_record(channel, message_id, conn->user_id);
    g_event_flags |= P2P_EVENT_MESSAGES | P2P_EVENT_CHANNELS;
    save_store();
}

static void handle_history_sync(P2PConn *conn, cJSON *root)
{
    int channel_id = json_int(root, "channelId", 0);
    if (channel_id < 1)
        return;
    bool direct = jbool(root, "direct", false);
    cJSON *channel = NULL;
    if (!conn)
        return;
    if (direct) {
        if (!conn_may_dm(conn))
            return;
        channel = dm_ensure_from_meta(NULL, conn->peer_id, conn->user_id);
    } else {
        int guild_id = json_int(root, "guildId", 0);
        const cJSON *guild_meta =
            cJSON_GetObjectItemCaseSensitive(root, "guild");
        const cJSON *channel_meta =
            cJSON_GetObjectItemCaseSensitive(root, "channel");
        if (guild_id < 1 && cJSON_IsObject(guild_meta))
            guild_id = json_int(guild_meta, "id", 0);
        if (guild_id <= LEGACY_GUILD_ID)
            return;
        cJSON *guild = guild_ensure_from_meta(guild_meta, guild_id);
        if (!guild)
            guild = guild_find(guild_id);
        channel = channel_ensure_from_meta(guild, channel_meta, channel_id);
    }
    if (!channel)
        return;
    const cJSON *messages =
        cJSON_GetObjectItemCaseSensitive(root, "messages");
    bool inserted = false;
    cJSON *gone = NULL;
    cJSON_ArrayForEach(gone, cJSON_GetObjectItemCaseSensitive(root, "deleted")) {
        int id = json_int(gone, "id", 0);

        if (id > 0 && conn && json_int(gone, "senderId", 0) == conn->user_id &&
            !message_find_by(cJSON_GetObjectItemCaseSensitive(channel, "deleted"),
                             id, conn->user_id, NULL)) {
            message_delete_record(channel, id, conn->user_id);
            inserted = true;
        }
    }
    if (cJSON_IsArray(messages)) {
        cJSON *item = NULL;
        cJSON_ArrayForEach(item, messages) {
            int sender = json_int(item, "senderId", 0);
            cJSON *old = message_find_by(channel_messages(channel),
                                         json_int(item, "id", 0), sender, NULL);
            if (old) {
                int newer = strcmp(jstr(item, "editedAt", ""),
                                   jstr(old, "editedAt", ""));
                bool pinned = jbool(item, "pinned", false);
                if (conn && sender == conn->user_id &&
                    (newer > 0 ||
                     (!newer && pinned != jbool(old, "pinned", false)))) {
                    if (newer > 0) {
                        jset_str(old, "content", jstr(item, "content", ""));
                        jset_str(old, "editedAt", jstr(item, "editedAt", ""));
                    }
                    jset_bool(old, "pinned", pinned);
                    g_store_dirty = inserted = true;
                }
                continue;
            }
            /* Unsigned relayed messages cannot be verified: accept only
             * what this peer wrote. */
            cJSON *copy = cJSON_Duplicate(item, true);
            if (copy && !bind_author(conn, copy))
                cJSON_Delete(copy);
            else if (copy && message_insert(channel, copy))
                inserted = true;
        }
    }
    if (inserted) {
        g_event_flags |= P2P_EVENT_MESSAGES | P2P_EVENT_CHANNELS;
        save_store();
    } else if (g_store_dirty) {
        save_store();
    }
}

static void handle_voice_presence(P2PConn *conn, cJSON *root)
{
    if (!conn || !conn->peer_id[0])
        return;
    P2PPeer *peer = peer_find_by_id(conn->peer_id);
    if (!peer)
        peer = peer_find_or_add(conn->peer_id);
    if (!peer)
        return;
    peer->user_id = conn->user_id;
    peer->last_seen = time(NULL);
    peer->online = true;
    peer_update_voice(peer, json_int(root, "channelId", 0),
                      jstr(root, "sessionId", ""),
                      jbool(root, "selfMute", false),
                      jbool(root, "selfDeaf", false),
                      jbool(root, "video", false));
}

#if !defined(__EMSCRIPTEN__)
static void handle_voice_audio(P2PConn *conn, cJSON *root)
{
    int cid = json_int(root, "channelId", 0);
    if (cid < 1 || cid != g_self_voice_channel || !is_friend(conn->user_id))
        return;
    const cJSON *f;
    cJSON_ArrayForEach(f, cJSON_GetObjectItemCaseSensitive(root, "frames"))
        if (cJSON_IsString(f))
            voice_receive_frame(conn->user_id, f->valuestring);
}

static void pump_voice_audio(void)
{
    char b64[180];
    cJSON *msg = cJSON_CreateObject();
    cJSON_AddStringToObject(msg, "type", "voice_audio");
    cJSON_AddNumberToObject(msg, "channelId", g_self_voice_channel);
    cJSON *frames = cJSON_AddArrayToObject(msg, "frames");
    while (voice_take_frame(b64, sizeof(b64)))
        cJSON_AddItemToArray(frames, cJSON_CreateString(b64));
    for (int i = 0; cJSON_GetArraySize(frames) && i < P2P_MAX_CONNS; ++i) {
        P2PConn *c = &g_conns[i];
        if (!c->used || !c->hello_received || c->connecting ||
            !is_friend(c->user_id) || c->outlen - c->outoff > 4096)
            continue;
        P2PPeer *p = peer_find_by_id(c->peer_id);
        if (p && g_self_voice_channel > 0 &&
            p->voice_channel_id == g_self_voice_channel)
            conn_send_json(c, msg);
    }
    cJSON_Delete(msg);
}
#endif

static void handle_voice_signal(P2PConn *conn, cJSON *root)
{
    int target = json_int(root, "targetUserId", 0);
    if (target > 0 && target != g_self_user_id)
        return;
    int from = conn ? conn->user_id : 0;
    if (from < 1 || from == g_self_user_id ||
        !is_friend(from))
        return;
    cJSON *sig = cJSON_CreateObject();
    if (!sig)
        return;
    cJSON_AddNumberToObject(sig, "channelId", json_int(root, "channelId", 0));
    cJSON_AddNumberToObject(sig, "fromUserId", from);
    cJSON_AddStringToObject(sig, "type",
                            jstr(root, "signalType", jstr(root, "signal_type", "")));
    const cJSON *sdp = cJSON_GetObjectItemCaseSensitive(root, "sdp");
    if (sdp)
        cJSON_AddItemToObject(sig, "sdp", cJSON_Duplicate(sdp, true));
    const cJSON *cand = cJSON_GetObjectItemCaseSensitive(root, "candidate");
    if (cand)
        cJSON_AddItemToObject(sig, "candidate", cJSON_Duplicate(cand, true));
    char *text = cJSON_PrintUnformatted(sig);
    cJSON_Delete(sig);
    if (text) {
        incoming_signal_push(text);
        cJSON_free(text);
    }
}

static void handle_read_receipt(P2PConn *conn, cJSON *root)
{
    int channel_id = json_int(root, "channelId", 0);
    int user_id = json_int(root, "userId", 0);
    int last_read = json_int(root, "lastReadMessageId", 0);
    cJSON *dm = dm_find(channel_id);
    if (!dm || !conn || strcmp(jstr(dm, "peerPeerId", ""), conn->peer_id) != 0)
        return;
    if (user_id > 0 && user_id != json_int(dm, "peerUserId", 0))
        return;
    if (json_int(dm, "peerLastReadMessageId", 0) != last_read) {
        jset_int(dm, "peerLastReadMessageId", last_read);
        g_event_flags |= P2P_EVENT_MESSAGES | P2P_EVENT_CHANNELS;
        save_store();
    }
}


#define FILE_CHUNK 49152
#define FILE_MAX (100 * 1024 * 1024)
/* One chunk on the wire. It is base64 inside one Noise message, which holds at
 * most 65535 bytes. Must divide FILE_CHUNK (the on-disk record size). */
#define FILE_WIRE_CHUNK 24576
#define FILE_WINDOW 16     /* chunks in flight: 384 KB per round trip */
#define FILE_REQS_PER_SEC 50 /* stays under P2P_MAX_MSGS_PER_SEC both ways */
#define DL_RETRY_SECS 20   /* silence before asking again from "got" */
#define DL_GIVE_UP_SECS 180
static struct {
    int id, sender, channel, got, asked, total, step;
    time_t last, tried;
    bool open; /* first reply arrived, so more may be requested */
    char path[900], part[910];
} g_dl;
/* ---- encrypted attachment files: magic, then one sealed record per chunk ---- */
#define ATT_MAGIC "EMBF1\n"
#define ATT_HDR 6
#define ATT_REC (FILE_CHUNK + 40) /* 24 byte nonce + 16 byte tag */

static bool att_is_sealed(const char *path)
{
    char magic[ATT_HDR];
    FILE *f = fopen(path, "rb");
    bool yes = f && fread(magic, 1, ATT_HDR, f) == ATT_HDR &&
               memcmp(magic, ATT_MAGIC, ATT_HDR) == 0;
    if (f)
        fclose(f);
    return yes;
}

static long att_plain_size(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0)
        return -1;
    if (!att_is_sealed(path))
        return (long)st.st_size;
    long body = (long)st.st_size - ATT_HDR, rest = body % ATT_REC;
    return body / ATT_REC * FILE_CHUNK + (rest > 40 ? rest - 40 : 0);
}

/* The "last record" flag is authenticated, so truncation is detected. */
static void att_aad(char *aad, size_t size, long index, bool last)
{
    snprintf(aad, size, "att:%ld:%d", index, last ? 1 : 0);
}

static bool att_put(FILE *f, long index, const unsigned char *data, size_t n, bool last)
{
    char aad[48];
    att_aad(aad, sizeof(aad), index, last);
    uint8_t *enc = NULL;
    size_t len = 0;
    if (!vault_encrypt(data, n, (const uint8_t *)aad, strlen(aad), &enc, &len))
        return false;
    bool ok = fseek(f, ATT_HDR + index * ATT_REC, SEEK_SET) == 0 &&
              fwrite(enc, 1, len, f) == len;
    free(enc);
    return ok;
}

static bool att_get(FILE *f, long index, long total, unsigned char *out, size_t *n)
{
    long left = total - index * FILE_CHUNK;
    if (left <= 0)
        return false;
    size_t want = left > FILE_CHUNK ? FILE_CHUNK : (size_t)left;
    static unsigned char rec[ATT_REC];
    if (fseek(f, ATT_HDR + index * ATT_REC, SEEK_SET) != 0 ||
        fread(rec, 1, want + 40, f) != want + 40)
        return false;
    char aad[48];
    att_aad(aad, sizeof(aad), index, left <= FILE_CHUNK);
    uint8_t *plain = NULL;
    size_t len = 0;
    if (!vault_decrypt(rec, want + 40, (const uint8_t *)aad, strlen(aad), &plain, &len))
        return false;
    bool ok = len == want;
    if (ok)
        memcpy(out, plain, len);
    free(plain);
    *n = len;
    return ok;
}

/* Reads plaintext at any offset. Files from older versions are not sealed. */
static size_t att_read(const char *path, long off, unsigned char *out, size_t n)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    size_t done = 0;
    if (!att_is_sealed(path)) {
        done = fseek(f, off, SEEK_SET) ? 0 : fread(out, 1, n, f);
    } else {
        long total = att_plain_size(path);
        static unsigned char chunk[FILE_CHUNK];
        size_t len = 0;
        while (done < n && att_get(f, (off + (long)done) / FILE_CHUNK, total, chunk, &len)) {
            size_t skip = (size_t)((off + (long)done) % FILE_CHUNK);
            if (skip >= len)
                break;
            size_t take = len - skip < n - done ? len - skip : n - done;
            memcpy(out + done, chunk + skip, take);
            done += take;
        }
    }
    fclose(f);
    return done;
}

/* seal: plaintext -> sealed file.  !seal: sealed -> private plaintext copy. */
static bool att_convert(const char *from, const char *to, bool seal)
{
    struct stat st;
    if (stat(from, &st) != 0)
        return false;
    long total = seal ? (long)st.st_size : att_plain_size(from);
    char tmp[1100];
    snprintf(tmp, sizeof(tmp), "%s.tmp", to);
    FILE *in = fopen(from, "rb");
    FILE *out = in ? fopen(tmp, "wb") : NULL;
    bool ok = out != NULL && total >= 0;
#if !defined(_WIN32)
    ok = ok && fchmod(fileno(out), 0600) == 0;
#endif
    if (ok && seal)
        ok = fwrite(ATT_MAGIC, 1, ATT_HDR, out) == ATT_HDR;
    static unsigned char buf[FILE_CHUNK];
    for (long i = 0; ok && i * FILE_CHUNK < total; ++i) {
        long left = total - i * FILE_CHUNK;
        size_t n = left > FILE_CHUNK ? FILE_CHUNK : (size_t)left;
        if (seal)
            ok = fread(buf, 1, n, in) == n && att_put(out, i, buf, n, left <= FILE_CHUNK);
        else
            ok = att_get(in, i, total, buf, &n) && fwrite(buf, 1, n, out) == n;
    }
    if (in)
        fclose(in);
    if (out && fclose(out) != 0)
        ok = false;
#if defined(_WIN32)
    if (ok)
        remove(to);
#endif
    ok = ok && rename(tmp, to) == 0;
    if (out && !ok)
        remove(tmp);
    return ok;
}

/* Gives the UI and other apps a readable copy, removed at start and exit. */
static bool att_expose(const char *stored, const char *tag, char *out, size_t size)
{
    if (!att_is_sealed(stored)) {
        snprintf(out, size, "%s", stored);
        return access(stored, R_OK) == 0;
    }
    char dir[600];
    snprintf(dir, sizeof(dir), "%s/open", g_data_dir);
    if (!mkdir_p(dir))
        return false;
    snprintf(out, size, "%s/%s", dir, tag);
    struct stat st;
    if (stat(out, &st) == 0 && (long)st.st_size == att_plain_size(stored))
        return true;
    return att_convert(stored, out, false);
}

/* remove_all: delete the files in data_dir/sub, else seal old plaintext ones. */
static void att_sweep(const char *sub, bool remove_all)
{
#if defined(__EMSCRIPTEN__)
    (void)sub;
    (void)remove_all;
#else
    char dir[600];
    snprintf(dir, sizeof(dir), "%s/%s", g_data_dir, sub);
    DIR *d = g_data_dir[0] ? opendir(dir) : NULL;
    if (!d)
        return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        char path[900];
        if (e->d_name[0] == '.' ||
            snprintf(path, sizeof(path), "%s/%s", dir, e->d_name) >= (int)sizeof(path))
            continue;
        const char *dot = strrchr(e->d_name, '.');
        if (remove_all)
            unlink(path);
        else if (vault_is_ready() && !att_is_sealed(path) &&
                 !(dot && (!strcmp(dot, ".part") || !strcmp(dot, ".tmp"))))
            (void)att_convert(path, path, true);
    }
    closedir(d);
#endif
}

static const char FB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static cJSON *find_attachment(cJSON *list, int id)
{
    cJSON *a = NULL;
    cJSON_ArrayForEach(a, list)
        if (json_int(a, "id", 0) == id)
            return a;
    return NULL;
}

static bool my_message_has(cJSON *channel, int id)
{
    cJSON *m = NULL;
    cJSON_ArrayForEach(m, channel_messages(channel))
        if (json_int(m, "senderId", 0) == g_self_user_id &&
            find_attachment(cJSON_GetObjectItemCaseSensitive(m, "attachments"), id))
            return true;
    return false;
}

static struct {
    int id, done, total;
    bool active, is_upload;
    time_t last;
} g_xfer;

bool p2p_transfer_progress(int *out_percent, int *out_done_bytes,
                           int *out_total_bytes, bool *out_is_upload)
{
    int done = g_xfer.done, total = g_xfer.total;
    bool upload = true;
    if (g_dl.id && g_dl.total > 0) { /* shown from the first moment */
        done = g_dl.got;
        total = g_dl.total;
        upload = false;
    } else if (!g_xfer.active || total <= 0) {
        return false;
    } else if (time(NULL) - g_xfer.last > 30) {
        g_xfer.active = false;
        return false;
    }
    int pct = (int)((int64_t)done * 100 / total);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    if (out_percent) *out_percent = pct;
    if (out_done_bytes) *out_done_bytes = done;
    if (out_total_bytes) *out_total_bytes = total;
    if (out_is_upload) *out_is_upload = upload;
    return true;
}

static void handle_file_get(P2PConn *conn, cJSON *root)
{
    int id = json_int(root, "id", 0), off = json_int(root, "offset", -1);
    bool is_dm = false, allowed = false;
    cJSON *owner = NULL, *dm = NULL;
    cJSON *ch = channel_find_any(json_int(root, "fileChannel", 0), &is_dm, &owner);
    if (ch && !is_dm)
        allowed = conn_granted(conn, json_int(owner, "id", 0)) && my_message_has(ch, id);
    cJSON_ArrayForEach(dm, ensure_array(g_store, "dms"))
        if (json_int(dm, "peerUserId", 0) == conn->user_id && my_message_has(dm, id))
            allowed = true;
    cJSON *a = find_attachment(ensure_array(g_store, "attachments"), id);
    if (!allowed || !a || off < 0)
        return;
    char path[900];
    snprintf(path, sizeof(path), "%s/attachments/%s", g_data_dir, jstr(a, "storedName", ""));
    static unsigned char raw[FILE_WIRE_CHUNK];
    static char text[FILE_WIRE_CHUNK / 3 * 4 + 1];
    size_t n = att_read(path, off, raw, sizeof(raw));
    if (n == 0 && att_plain_size(path) != off)
        return;
    char *o = text;
    for (size_t i = 0; i < n; i += 3) {
        unsigned v = (unsigned)raw[i] << 16;
        if (i + 1 < n) v |= (unsigned)raw[i + 1] << 8;
        if (i + 2 < n) v |= raw[i + 2];
        *o++ = FB64[v >> 18];
        *o++ = FB64[(v >> 12) & 63];
        *o++ = i + 1 < n ? FB64[(v >> 6) & 63] : '=';
        *o++ = i + 2 < n ? FB64[v & 63] : '=';
    }
    *o = '\0';
    int total_sz = json_int(a, "size", 0);
    g_xfer.id = id;
    g_xfer.done = off + (int)n;
    g_xfer.total = total_sz;
    g_xfer.is_upload = true;
    g_xfer.last = time(NULL);
    g_xfer.active = (total_sz > 0 && g_xfer.done < total_sz);
    cJSON *msg = cJSON_CreateObject();
    cJSON_AddStringToObject(msg, "type", "file_data");
    cJSON_AddNumberToObject(msg, "id", id);
    cJSON_AddNumberToObject(msg, "offset", off);
    cJSON_AddNumberToObject(msg, "total", total_sz);
    cJSON_AddStringToObject(msg, "data", text);
    conn_send_json(conn, msg);
    cJSON_Delete(msg);
}

static bool request_chunk(P2PConn *conn, int offset)
{
    cJSON *msg = cJSON_CreateObject();
    cJSON_AddStringToObject(msg, "type", "file_get");
    cJSON_AddNumberToObject(msg, "fileChannel", g_dl.channel);
    cJSON_AddNumberToObject(msg, "id", g_dl.id);
    cJSON_AddNumberToObject(msg, "offset", offset);
    bool ok = conn_send_json(conn, msg);
    cJSON_Delete(msg);
    return ok;
}

/* Keep FILE_WINDOW requests outstanding instead of one per round trip. */
static void fill_window(P2PConn *conn)
{
    static time_t second;
    static int sent;
    if (second != time(NULL)) {
        second = time(NULL);
        sent = 0;
    }
    while (sent < FILE_REQS_PER_SEC && g_dl.asked < g_dl.total &&
           g_dl.asked - g_dl.got < FILE_WINDOW * FILE_WIRE_CHUNK) {
        if (!request_chunk(conn, g_dl.asked))
            break;
        g_dl.asked += FILE_WIRE_CHUNK;
        ++sent;
    }
}

static P2PConn *conn_for_user(int user_id)
{
    for (int i = 0; i < P2P_MAX_CONNS; ++i) {
        P2PConn *c = &g_conns[i];
        if (c->used && c->hello_received && !c->connecting && c->user_id == user_id)
            return c;
    }
    return NULL;
}

/* Retries stalled downloads (also across reconnects). */
static void download_tick(void)
{
    if (!g_dl.id)
        return;
    time_t now = time(NULL);
    if (now - g_dl.last >= DL_GIVE_UP_SECS) {
        g_dl.id = 0; /* the .part file stays, so a later try resumes */
        g_event_flags |= P2P_EVENT_MESSAGES;
        return;
    }
    if (now - g_dl.last < DL_RETRY_SECS || now - g_dl.tried < DL_RETRY_SECS) {
        P2PConn *live = g_dl.open ? conn_for_user(g_dl.sender) : NULL;
        if (live)
            fill_window(live); /* resume after the per-second cap */
        return;
    }
    g_dl.tried = now;
    g_dl.open = false;
    P2PConn *c = conn_for_user(g_dl.sender);
    if (c) {
        g_dl.asked = g_dl.got;
        if (request_chunk(c, g_dl.got))
            g_dl.asked += FILE_WIRE_CHUNK;
    }
}

static void handle_file_data(P2PConn *conn, cJSON *root)
{
    int total = json_int(root, "total", -1);
    if (!g_dl.id || conn->user_id != g_dl.sender || json_int(root, "id", 0) != g_dl.id ||
        json_int(root, "offset", -1) != g_dl.got || total < 0 || total > FILE_MAX)
        return;
    static unsigned char raw[FILE_CHUNK];
    unsigned v = 0;
    int bits = 0;
    size_t n = 0;
    for (const char *s = jstr(root, "data", ""); *s && *s != '='; ++s) {
        const char *c = strchr(FB64, *s);
        if (!c)
            return;
        v = (v << 6) | (unsigned)(c - FB64);
        if ((bits += 6) >= 8) {
            if (n == sizeof(raw))
                return;
            raw[n++] = (unsigned char)(v >> (bits -= 8));
        }
    }
    int left = total - g_dl.got;
    if (left < 0 || n != (size_t)(left > FILE_WIRE_CHUNK ? FILE_WIRE_CHUNK : left))
        return; /* every chunk but the last is exactly full */

    /* Collect wire chunks into one on-disk record, then seal and write it. */
    static unsigned char record[FILE_CHUNK];
    size_t at = (size_t)(g_dl.got % FILE_CHUNK), have = at + n;
    long index = g_dl.got / FILE_CHUNK;
    bool last = g_dl.got + (int)n >= total;
    memcpy(record + at, raw, n);
    if (have == FILE_CHUNK || last) {
        FILE *f = fopen(g_dl.part, index ? "r+b" : "wb");
        if (!f)
            return;
        bool ok = index || fwrite(ATT_MAGIC, 1, ATT_HDR, f) == ATT_HDR;
        if (ok && have)
            ok = att_put(f, index, record, have, last);
        if (fclose(f) != 0 || !ok)
            return;
    }
    g_dl.open = true;
    g_dl.got += (int)n;
    g_dl.total = total;
    g_dl.last = time(NULL);
    int step = total > 0 ? (int)((int64_t)g_dl.got * 20 / total) : 20;
    if (step != g_dl.step) { /* redraw every 5% */
        g_dl.step = step;
        g_event_flags |= P2P_EVENT_MESSAGES;
    }
    if (g_dl.got >= total) {
#ifdef _WIN32
        if (!ember_replace_file(g_dl.part, g_dl.path))
            remove(g_dl.part);
#else
        if (rename(g_dl.part, g_dl.path) != 0)
            remove(g_dl.part);
#endif
        g_dl.id = 0;
        g_event_flags |= P2P_EVENT_MESSAGES;
    } else if (n) {
        fill_window(conn);
    }
}

int p2p_download_percent(int channel_id, int message_id, int index)
{
    cJSON *ch = channel_find_any(channel_id, NULL, NULL);
    cJSON *m = ch ? message_find_in_array(channel_messages(ch), message_id, NULL) : NULL;
    cJSON *a = m ? cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(m, "attachments"), index) : NULL;
    if (!a || !g_dl.id || g_dl.total <= 0 || g_dl.id != json_int(a, "id", 0) ||
        g_dl.sender != json_int(m, "senderId", 0))
        return -1; /* not the file being downloaded right now */
    return (int)((int64_t)g_dl.got * 100 / g_dl.total);
}

int p2p_attachment(int channel_id, int message_id, int index, char *out, size_t size)
{
    cJSON *ch = channel_find_any(channel_id, NULL, NULL);
    cJSON *m = ch ? message_find_in_array(channel_messages(ch), message_id, NULL) : NULL;
    cJSON *a = m ? cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(m, "attachments"), index) : NULL;
    if (!a)
        return -1;
    int id = json_int(a, "id", 0), sender = json_int(m, "senderId", 0);
    if (sender == g_self_user_id) {
        cJSON *mine = find_attachment(ensure_array(g_store, "attachments"), id);
        if (!mine)
            return -1;
        char stored[900];
        snprintf(stored, sizeof(stored), "%s/attachments/%s", g_data_dir,
                 jstr(mine, "storedName", ""));
        return att_expose(stored, jstr(mine, "storedName", ""), out, size) ? 1 : -1;
    }
    char name[96];
    sanitize_filename(jstr(a, "filename", "file"), name, sizeof(name));
    char dir[600], path[900];
    snprintf(dir, sizeof(dir), "%s/downloads", g_data_dir);
    snprintf(path, sizeof(path), "%s/%d_%d_%s", dir, sender, id, name);
    if (access(path, R_OK) == 0)
        return att_expose(path, strrchr(path, '/') + 1, out, size) ? 1 : -1;
    P2PConn *c = conn_for_user(sender);
    if (g_dl.id) {
        if (g_dl.id == id && g_dl.sender == sender)
            return 0;
        return c ? 0 : -1; /* queued behind the current download */
    }
    if (!c || !mkdir_p(dir))
        return -1;
    memset(&g_dl, 0, sizeof(g_dl));
    g_dl.id = id;
    g_dl.sender = sender;
    g_dl.channel = channel_id;
    g_dl.total = json_int(a, "size", 0);
    g_dl.last = g_dl.tried = time(NULL);
    snprintf(g_dl.path, sizeof(g_dl.path), "%s", path);
    snprintf(g_dl.part, sizeof(g_dl.part), "%s.part", path);
    struct stat st;
    if (stat(g_dl.part, &st) == 0 && att_is_sealed(g_dl.part)) {
        long whole = (long)(st.st_size - ATT_HDR) / ATT_REC * FILE_CHUNK;
        if (whole > 0 && whole < g_dl.total)
            g_dl.got = (int)whole;
    }
    /* one request first; the reply confirms the size and opens the window */
    if (request_chunk(c, g_dl.got)) {
        g_dl.asked = g_dl.got + FILE_WIRE_CHUNK;
        return 0;
    }
    g_dl.id = 0;
    return -1;
}

static void handle_typing(P2PConn *conn, cJSON *root)
{
    int channel_id = json_int(root, "channelId", 0);
    if (!conn || channel_id < 1)
        return;
    P2PPeer *peer = peer_find_by_id(conn->peer_id);
    const char *name = peer ? peer->display_name : "";
    if (!name[0])
        name = "Someone";
    g_last_typing_channel = channel_id;
    copy_text(g_last_typing_name, sizeof(g_last_typing_name), name);
    g_typing_pending = true;
    g_event_flags |= P2P_EVENT_TYPING;
}

static void send_late_invite(P2PConn *conn)
{
    cJSON *dm = dm_find(g_invite_channel);
    if (!g_invite_channel || g_self_voice_channel != g_invite_channel ||
        time(NULL) - g_invite_at > 60 || !is_friend(conn->user_id) ||
        (dm && conn->user_id != json_int(dm, "peerUserId", 0)))
        return;
    cJSON *invite = cJSON_CreateObject();
    if (!invite)
        return;
    cJSON_AddStringToObject(invite, "type", "call_invite");
    cJSON_AddNumberToObject(invite, "channelId", g_invite_channel);
    cJSON_AddStringToObject(invite, "name", g_self_display_name);
    conn_send_json(conn, invite);
    cJSON_Delete(invite);
}

static bool is_valid_peer_id(const char *peer_id)
{
    if (!peer_id || !peer_id[0])
        return false;
    size_t len = strlen(peer_id);
    if (len > 63)
        return false;
    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)peer_id[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.'))
            return false;
    }
    return true;
}

static void handle_hello(P2PConn *conn, cJSON *root)
{
    if (!conn || !conn->e2ee_ready) {
        if (conn) conn_close(conn);
        return;
    }
    /* Reject duplicate hello messages to prevent mid-session rebinding. */
    if (conn->hello_received) {
        p2p_log("SECURITY: duplicate hello on authenticated connection; closing");
        conn_close(conn);
        return;
    }
    const char *peer_id = jstr(root, "peerId", "");
    int user_id = json_int(root, "userId", 0);
    if (!is_valid_peer_id(peer_id) || user_id < 1 ||
        strcmp(peer_id, g_self_peer_id) == 0 ||
        user_id == g_self_user_id) {
        conn_close(conn);
        return;
    }
    /* When we initiated a connection to a .onion address, bind the peer_id
     * tag to the dialed onion prefix to prevent onion/peerId impersonation. */
    const char *dial_tag = strchr(peer_id, '-');
    if (conn->initiated_by_us && strstr(conn->ip, ".onion") &&
        dial_tag && strlen(dial_tag + 1) == 20 &&
        strncmp(dial_tag + 1, conn->ip, 20) != 0) {
        p2p_log("SECURITY: peerId tag does not match dialed .onion address; closing");
        conn_close(conn);
        return;
    }
    /* Verify authenticated Noise static public key against pinned peer key. */
    uint8_t remote_pub[E2EE_KEY_LEN];
    if (!e2ee_noise_get_remote_pub(&conn->noise, remote_pub)) {
        conn_close(conn);
        return;
    }
    char remote_pub_b64[64];
    char remote_fp[24];
    e2ee_base64_encode(remote_pub, E2EE_KEY_LEN,
                       remote_pub_b64, sizeof(remote_pub_b64));
    e2ee_key_fingerprint(remote_pub, remote_fp, sizeof(remote_fp));
    /* Require explicit e2eePub matching the Noise-authenticated static key. */
    const char *peer_pub_b64 = jstr(root, "e2eePub", "");
    uint8_t claimed[E2EE_KEY_LEN + 4];
    if (!peer_pub_b64[0] ||
        e2ee_base64_decode(peer_pub_b64, claimed, sizeof(claimed)) != E2EE_KEY_LEN ||
        !e2ee_ct_equal(claimed, remote_pub, E2EE_KEY_LEN)) {
        p2p_log("SECURITY: hello e2eePub missing or mismatched with Noise key");
        e2ee_secure_zero(remote_pub, sizeof(remote_pub));
        conn_close(conn);
        return;
    }
    /* Check pin in both knownPeers and friends arrays, and prevent userId
     * hijacking across distinct peerIds. */
    cJSON *friends = ensure_array(g_store, "friends");
    cJSON *fit = NULL;
    cJSON_ArrayForEach(fit, friends) {
        cJSON *fuser = cJSON_GetObjectItemCaseSensitive(fit, "user");
        int fuid = json_int(fuser, "id", json_int(fit, "id", json_int(fit, "userId", 0)));
        const char *fpid = jstr(fuser, "peerId", jstr(fit, "peerId", ""));
        if (fuid == user_id && fpid[0] && strcmp(fpid, peer_id) != 0) {
            p2p_log("SECURITY: peer claimed existing friend's userId with different peerId; rejecting");
            e2ee_secure_zero(remote_pub, sizeof(remote_pub));
            conn_close(conn);
            return;
        }
    }
    cJSON *known = ensure_array(g_store, "knownPeers");
    cJSON *pin_entry = NULL;
    cJSON *it = NULL;
    cJSON_ArrayForEach(it, known) {
        const char *kpid = jstr(it, "peerId", "");
        int kuid = json_int(it, "userId", 0);
        bool same_peer = strcmp(kpid, peer_id) == 0;
        if ((!same_peer && kpid[0] && kuid == user_id) ||
            (same_peer && kuid > 0 && kuid != user_id)) {
            p2p_log("SECURITY: userId does not match the known peer; rejecting");
            e2ee_secure_zero(remote_pub, sizeof(remote_pub));
            conn_close(conn);
            return;
        }
        if (same_peer)
            pin_entry = it; /* keep scanning for userId conflicts */
    }
    if (pin_entry) {
        if (json_int(pin_entry, "userId", 0) < 1) {
            jset_int(pin_entry, "userId", user_id);
            save_store();
        }
        const char *pinned_b64 = jstr(pin_entry, "pinnedPub", "");
        if (pinned_b64[0]) {
            uint8_t pinned_pub[E2EE_KEY_LEN + 4];
            if (e2ee_base64_decode(pinned_b64, pinned_pub,
                                   sizeof(pinned_pub)) != E2EE_KEY_LEN ||
                !e2ee_ct_equal(pinned_pub, remote_pub, E2EE_KEY_LEN)) {
                char expected_fp[24] = "";
                if (e2ee_base64_decode(pinned_b64, pinned_pub,
                                       sizeof(pinned_pub)) == E2EE_KEY_LEN)
                    e2ee_key_fingerprint(pinned_pub, expected_fp, sizeof(expected_fp));
                fprintf(stderr,
                        "[p2p] SECURITY: KEY CHANGE DETECTED (expected fp=%s got fp=%s); rejecting connection\n",
                        expected_fp, remote_fp);
                e2ee_secure_zero(remote_pub, sizeof(remote_pub));
                conn_close(conn);
                return;
            }
        } else {
            jset_str(pin_entry, "pinnedPub", remote_pub_b64);
            jset_str(pin_entry, "pinnedFp", remote_fp);
            jset_bool(pin_entry, "verified", false);
            save_store();
        }
    } else if (known) {
        cJSON *entry = cJSON_CreateObject();
        if (entry) {
            cJSON_AddStringToObject(entry, "peerId", peer_id);
            cJSON_AddNumberToObject(entry, "userId", user_id);
            cJSON_AddStringToObject(entry, "pinnedPub", remote_pub_b64);
            cJSON_AddStringToObject(entry, "pinnedFp", remote_fp);
            cJSON_AddBoolToObject(entry, "verified", false);
            cJSON_AddItemToArray(known, entry);
            save_store();
        }
    }
    e2ee_secure_zero(remote_pub, sizeof(remote_pub));
    copy_text(conn->peer_id, sizeof(conn->peer_id), peer_id);
    conn->user_id = user_id;
    conn->hello_received = true;
    conn->last_activity = time(NULL);
    if (p2p_debug_enabled())
        fprintf(stderr, "[p2p] hello from %s on init=%d conn=%p\n", peer_id,
                conn->initiated_by_us ? 1 : 0, (void *)conn);

    P2PPeer *peer = peer_find_or_add(peer_id);
    if (!peer) {
        conn_close(conn);
        return;
    }

    const char *onion = jstr(root, "onion", "");
    const char *tag = strchr(peer_id, '-');
    if (tag && strlen(tag + 1) == 20 && strlen(onion) < sizeof(peer->ip) &&
        strstr(onion, ".onion") && strncmp(tag + 1, onion, 20) == 0) {
        copy_text(peer->ip, sizeof(peer->ip), onion);
        peer->port = P2P_ONION_PORT;
    }
    peer_update_from_obj(peer, root, conn->ip, conn->port);
    peer->direct_hint = false;


    bool we_are_smaller = strcmp(g_self_peer_id, peer_id) < 0;
    bool this_is_canonical =
        we_are_smaller ? conn->initiated_by_us : !conn->initiated_by_us;
    for (int i = 0; i < P2P_MAX_CONNS; ++i) {
        P2PConn *other = &g_conns[i];
        if (!other->used || other == conn || !other->hello_received ||
            strcmp(other->peer_id, peer_id) != 0)
            continue;
        bool other_canonical =
            we_are_smaller ? other->initiated_by_us : !other->initiated_by_us;
        if (time(NULL) - other->last_recv > 30) {
            conn_close(other);
        } else if (this_is_canonical && !other_canonical) {
            conn_close(other);
        } else if (!this_is_canonical && other_canonical) {
            conn_close(conn);
            return;
        } else if (other_canonical == this_is_canonical) {

            conn_close(conn);
            return;
        }
    }

    if (!conn->hello_sent)
        conn_send_hello(conn);

    cJSON *voice = voice_presence_message();
    if (voice) {
        conn_send_json(conn, voice);
        cJSON_Delete(voice);
    }
    if (conn->initiated_by_us) {
        cJSON *g = NULL;
        cJSON_ArrayForEach(g, ensure_array(g_store, "guilds")) {
            cJSON *h = NULL;
            cJSON_ArrayForEach(h, ensure_array(g, "hosts")) {
                if (jstr(g, "secret", "")[0] && cJSON_IsString(h) &&
                    strcmp(h->valuestring, conn->ip) == 0)
                    send_server_auth(conn, g);
            }
        }
    }
    send_pending_friend_requests_to_conn(conn);
    send_late_invite(conn);
    send_history_to_conn(conn, peer);
    g_event_flags |= P2P_EVENT_PRESENCE | P2P_EVENT_CHANNELS;
}

static void handle_conn_message_inner(P2PConn *conn, cJSON *root);

static void handle_conn_message(P2PConn *conn, cJSON *root)
{
    if (!root || !cJSON_IsObject(root) || !conn || !conn->used)
        return;
    const char *type = jstr(root, "type", "");
    if (!conn->e2ee_ready) {
        if (strcmp(type, "noise") == 0) {
            handle_noise_handshake(conn, root);
            return;
        }
        /* Reject all unencrypted non-handshake messages before Noise completes. */
        conn_close(conn);
        return;
    }
    /* After Noise completes, reject all plaintext (anti-downgrade). */
    if (strcmp(type, "e2ee") != 0) {
        conn_close(conn);
        return;
    }
    if (json_int(root, "v", 0) != 2) {
        conn_close(conn);
        return;
    }
    const char *ct_b64 = jstr(root, "c", "");
    if (!ct_b64[0] || strlen(ct_b64) > (size_t)P2P_LINE_LIMIT * 2) {
        conn_close(conn);
        return;
    }
    size_t ct_cap = (strlen(ct_b64) / 4) * 3 + 4;
    uint8_t *ct = malloc(ct_cap);
    char *pt = malloc(ct_cap + 1);
    if (!ct || !pt) {
        free(ct);
        free(pt);
        conn_close(conn);
        return;
    }
    int ct_len = e2ee_base64_decode(ct_b64, ct, ct_cap);
    size_t pt_len = 0;
    bool ok = ct_len >= E2EE_TAG_LEN &&
              e2ee_noise_decrypt(&conn->noise, ct, (size_t)ct_len,
                                 (uint8_t *)pt, ct_cap, &pt_len);
    e2ee_secure_zero(ct, ct_cap);
    free(ct);
    if (!ok) {
        e2ee_secure_zero(pt, ct_cap + 1);
        free(pt);
        p2p_log("Noise decrypt failed; terminating connection");
        conn_close(conn);
        return;
    }
    pt[pt_len] = '\0';
    if (memchr(pt, '\0', pt_len) != NULL) {
        e2ee_secure_zero(pt, pt_len);
        free(pt);
        conn_close(conn);
        return;
    }
    cJSON *inner = cJSON_ParseWithLength(pt, pt_len);
    e2ee_secure_zero(pt, pt_len);
    free(pt);
    if (!inner || !cJSON_IsObject(inner)) {
        cJSON_Delete(inner);
        conn_close(conn);
        return;
    }
    const char *inner_type = jstr(inner, "type", "");
    if (strcmp(inner_type, "e2ee") == 0 || strcmp(inner_type, "noise") == 0) {
        cJSON_Delete(inner);
        conn_close(conn);
        return;
    }
    handle_conn_message_inner(conn, inner);
    cJSON_Delete(inner);
}

static void handle_conn_message_inner(P2PConn *conn, cJSON *root)
{
    if (!root || !cJSON_IsObject(root) || !conn || !conn->used)
        return;
    const char *type = jstr(root, "type", "");
    if (strcmp(type, "hello") == 0) {
        handle_hello(conn, root);
        return;
    }
    if (strcmp(type, "noise_rekey") == 0) {
        p2p_log("Peer requested Noise session rekey; closing to re-handshake");
        conn_close(conn);
        return;
    }
    if (!conn->hello_received)
        return;
    if (conn_is_blocked(conn))
        return;
    P2PPeer *alive = peer_find_by_id(conn->peer_id);
    if (alive) {
        if (!alive->online)
            g_event_flags |= P2P_EVENT_PRESENCE | P2P_EVENT_CHANNELS;
        alive->online = true;
        alive->last_seen = time(NULL);
        if (strcmp(type, "ping") == 0) {
            const char *presence = jstr(root, "presence", "");
            if ((strcmp(presence, "online") == 0 ||
                 strcmp(presence, "idle") == 0 ||
                 strcmp(presence, "dnd") == 0) &&
                strcmp(presence, alive->presence) != 0) {
                copy_text(alive->presence, sizeof(alive->presence), presence);
                g_event_flags |= P2P_EVENT_PRESENCE | P2P_EVENT_CHANNELS;
            }
        }
    }
    int server = msg_guild_id(root);
    if (server != 0 && (server < 0 || !conn_granted(conn, server)))
        return;
    cJSON *meta = cJSON_GetObjectItemCaseSensitive(root, "guild");
    if (cJSON_IsObject(meta))
        cJSON_DeleteItemFromObjectCaseSensitive(meta, "owner");
    if (strcmp(type, "server_auth") == 0)
        handle_server_auth(conn, root);
    else if (strcmp(type, "chat_message") == 0)
        handle_chat_message(conn, root);
    else if (strcmp(type, "chat_update") == 0)
        handle_chat_update(conn, root);
    else if (strcmp(type, "chat_delete") == 0)
        handle_chat_delete(conn, root);
    else if (strcmp(type, "history_sync") == 0)
        handle_history_sync(conn, root);
    else if (strcmp(type, "guild_sync") == 0)
        merge_guild_sync(cJSON_GetObjectItemCaseSensitive(root, "guild"));
    else if (strcmp(type, "dm_open") == 0 && conn_may_dm(conn))
        dm_ensure_from_meta(cJSON_GetObjectItemCaseSensitive(root, "dm"),
                            conn->peer_id, conn->user_id);
    else if (strcmp(type, "read_receipt") == 0)
        handle_read_receipt(conn, root);
    else if (strcmp(type, "file_get") == 0)
        handle_file_get(conn, root);
    else if (strcmp(type, "file_data") == 0)
        handle_file_data(conn, root);
    else if (strcmp(type, "typing") == 0)
        handle_typing(conn, root);
    else if (strcmp(type, "call_decline") == 0)
        handle_call_decline(conn, root);
    else if (strcmp(type, "call_invite") == 0)
        handle_call_invite(conn, root);
    else if (strcmp(type, "voice_presence") == 0)
        handle_voice_presence(conn, root);
#if !defined(__EMSCRIPTEN__)
    else if (strcmp(type, "voice_audio") == 0)
        handle_voice_audio(conn, root);
#endif
    else if (strcmp(type, "voice_signal") == 0)
        handle_voice_signal(conn, root);
    else if (strcmp(type, "friend_request") == 0)
        handle_friend_request(conn, root);
    else if (strcmp(type, "friend_accept") == 0)
        handle_friend_accept(conn, root);
    else if (strcmp(type, "friend_decline") == 0)
        handle_friend_decline(conn, root);
    else if (strcmp(type, "friend_cancel") == 0)
        handle_friend_cancel(conn, root);
    else if (strcmp(type, "friend_remove") == 0)
        handle_friend_remove(conn, root);
}

static void conn_process_line(P2PConn *conn, char *line)
{
    if (!conn || !line)
        return;
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == '\n'))
        line[--len] = '\0';
    if (len == 0)
        return;
    cJSON *root = cJSON_ParseWithLength(line, len);
    if (!root)
        return;
    handle_conn_message(conn, root);
    cJSON_Delete(root);
}


static int g_discovery_port = P2P_DISCOVERY_PORT;

static bool network_init(void)
{
    if (g_network_ready)
        return true;
    g_network_ready = true;
#if defined(__EMSCRIPTEN__)
    return true;
#else
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        g_network_ready = false;
        return false;
    }
#endif
    const char *disc_env = getenv("AROMA_P2P_DISCOVERY_PORT");
    if (disc_env && atoi(disc_env) > 0 && atoi(disc_env) < 65536)
        g_discovery_port = atoi(disc_env);
    int tcp_env = P2P_TCP_PORT;
    const char *port_env = getenv("AROMA_P2P_PORT");
    if (port_env && atoi(port_env) > 0 && atoi(port_env) < 65536)
        tcp_env = atoi(port_env);

    g_udp_fd = -1;
    if (g_udp_fd >= 0) {
        int yes = 1;
        setsockopt(g_udp_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
#ifdef SO_REUSEPORT
        setsockopt(g_udp_fd, SOL_SOCKET, SO_REUSEPORT, &yes, sizeof(yes));
#endif
        setsockopt(g_udp_fd, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons((uint16_t)g_discovery_port);
        if (bind(g_udp_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
            close(g_udp_fd);
            g_udp_fd = -1;
        } else {
            set_nonblocking(g_udp_fd);
        }
    }

    g_tcp_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (g_tcp_fd >= 0) {
        int yes = 1;
        setsockopt(g_tcp_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons((uint16_t)tcp_env);
        if (bind(g_tcp_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
            addr.sin_port = 0;
            if (bind(g_tcp_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
                close(g_tcp_fd);
                g_tcp_fd = -1;
            }
        }
        if (g_tcp_fd >= 0) {
            if (listen(g_tcp_fd, 16) != 0) {
                close(g_tcp_fd);
                g_tcp_fd = -1;
            } else {
                socklen_t alen = sizeof(addr);
                if (getsockname(g_tcp_fd, (struct sockaddr *)&addr, &alen) == 0)
                    g_tcp_port = ntohs(addr.sin_port);
                else
                    g_tcp_port = tcp_env;
                set_nonblocking(g_tcp_fd);
                nat_open(g_tcp_port);
            }
        }
    }
    if (g_tcp_port <= 0)
        g_tcp_port = tcp_env;
    return g_udp_fd >= 0 || g_tcp_fd >= 0;
#endif
}

static void get_local_ip(char *out, size_t out_size)
{
    if (!out || out_size == 0)
        return;
    copy_text(out, out_size, "127.0.0.1");
#if !defined(__EMSCRIPTEN__)
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0)
        return;
    struct sockaddr_in remote;
    memset(&remote, 0, sizeof(remote));
    remote.sin_family = AF_INET;
    remote.sin_port = htons(80);
    inet_pton(AF_INET, "8.8.8.8", &remote.sin_addr);
    if (connect(fd, (struct sockaddr *)&remote, sizeof(remote)) == 0) {
        struct sockaddr_in local;
        socklen_t len = sizeof(local);
        if (getsockname(fd, (struct sockaddr *)&local, &len) == 0) {
            char ip[64];
            if (inet_ntop(AF_INET, &local.sin_addr, ip, sizeof(ip)) &&
                ip[0] && strcmp(ip, "0.0.0.0") != 0)
                copy_text(out, out_size, ip);
        }
    }
    close(fd);
#endif
}

#if !defined(__EMSCRIPTEN__)
static bool g_stun_done = false;
static bool g_stun_ok = false;
static char g_stun_ip[64] = "";
static time_t g_stun_when = 0;

static bool stun_discover_public_ip(char *out, size_t out_size)
{
    if (!out || out_size == 0)
        return false;
    out[0] = '\0';
    const char *stun = getenv("AROMA_P2P_STUN");
    if (!stun || !stun[0] || strcmp(stun, "0") == 0 ||
        strcasecmp(stun, "off") == 0 || strcasecmp(stun, "false") == 0)
        return false;
    time_t now = time(NULL);
    if (g_stun_done && now - g_stun_when < 300) {
        if (g_stun_ok && g_stun_ip[0]) {
            copy_text(out, out_size, g_stun_ip);
            return true;
        }
        return false;
    }

    char host[128] = "stun.l.google.com";
    char port[16] = "19302";
    const char *configured = stun;
    if (strcmp(stun, "1") == 0 || strcasecmp(stun, "true") == 0 ||
        strcasecmp(stun, "on") == 0) {
        configured = "stun.l.google.com:19302";
    }
    const char *colon = strrchr(configured, ':');
    if (colon && colon != configured) {
        size_t hlen = (size_t)(colon - configured);
        if (hlen >= sizeof(host))
            hlen = sizeof(host) - 1;
        memcpy(host, configured, hlen);
        host[hlen] = '\0';
        copy_text(port, sizeof(port), colon + 1);
    } else {
        copy_text(host, sizeof(host), configured);
    }

    struct addrinfo hints;
    struct addrinfo *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host, port, &hints, &res) != 0 || !res) {
        if (res)
            freeaddrinfo(res);
        g_stun_done = true;
        g_stun_ok = false;
        g_stun_when = now;
        return false;
    }

    int fd = -1;
    struct addrinfo *ai = NULL;
    for (ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd >= 0)
            break;
    }
    if (fd < 0) {
        freeaddrinfo(res);
        g_stun_done = true;
        g_stun_ok = false;
        g_stun_when = now;
        return false;
    }

    unsigned char req[20];
    memset(req, 0, sizeof(req));

    req[0] = 0x00;
    req[1] = 0x01;

    req[2] = 0x00;
    req[3] = 0x00;

    req[4] = 0x21;
    req[5] = 0x12;
    req[6] = 0xA4;
    req[7] = 0x42;

    unsigned int seed = (unsigned int)time(NULL) ^ (unsigned int)getpid();
    for (int i = 8; i < 20; ++i) {
        seed = seed * 1664525u + 1013904223u + (unsigned int)i;
        req[i] = (unsigned char)(seed >> 16);
    }

#ifdef _WIN32
    DWORD timeout_ms = 1000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout_ms, sizeof(timeout_ms));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout_ms, sizeof(timeout_ms));
#else
    struct timeval tv;
    tv.tv_sec = 1;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif

    ssize_t sent = sendto(fd, req, sizeof(req), 0, ai->ai_addr, ai->ai_addrlen);
    if (sent != (ssize_t)sizeof(req)) {
        close(fd);
        freeaddrinfo(res);
        g_stun_done = true;
        g_stun_ok = false;
        g_stun_when = now;
        return false;
    }

    unsigned char resp[512];
    struct sockaddr_storage from;
    socklen_t from_len = sizeof(from);
    ssize_t got = recvfrom(fd, resp, sizeof(resp), 0, (struct sockaddr *)&from,
                           &from_len);
    close(fd);
    freeaddrinfo(res);
    g_stun_done = true;
    g_stun_when = now;
    g_stun_ok = false;
    if (got < 20)
        return false;

    if (resp[0] != 0x01 || resp[1] != 0x01)
        return false;
    uint16_t msg_len = (uint16_t)((resp[2] << 8) | resp[3]);
    if ((size_t)20 + msg_len > (size_t)got)
        msg_len = (uint16_t)((size_t)got - 20);
    if (memcmp(resp + 4, req + 4, 16) != 0)
        return false;

    size_t off = 20;
    while (off + 4 <= 20 + (size_t)msg_len) {
        uint16_t attr = (uint16_t)((resp[off] << 8) | resp[off + 1]);
        uint16_t alen = (uint16_t)((resp[off + 2] << 8) | resp[off + 3]);
        size_t aoff = off + 4;
        if (aoff + alen > (size_t)got)
            break;
        if ((attr == 0x0020 || attr == 0x0001) && alen >= 8 &&
            resp[aoff + 1] == 0x01) {
            uint16_t port = (uint16_t)((resp[aoff + 2] << 8) | resp[aoff + 3]);
            uint32_t ip = ((uint32_t)resp[aoff + 4] << 24) |
                          ((uint32_t)resp[aoff + 5] << 16) |
                          ((uint32_t)resp[aoff + 6] << 8) |
                          ((uint32_t)resp[aoff + 7]);
            if (attr == 0x0020) {
                port ^= 0x2112;
                ip ^= 0x2112A442u;
            }
            (void)port;
            snprintf(out, out_size, "%u.%u.%u.%u", (unsigned)((ip >> 24) & 0xff),
                     (unsigned)((ip >> 16) & 0xff),
                     (unsigned)((ip >> 8) & 0xff), (unsigned)(ip & 0xff));
            copy_text(g_stun_ip, sizeof(g_stun_ip), out);
            g_stun_ok = true;
            return true;
        }
        off = aoff + ((alen + 3) & ~3u);
    }
    return false;
}
#endif

static void get_advertised_host(char *out, size_t out_size)
{
    if (!out || out_size == 0)
        return;
    const char *host = getenv("AROMA_P2P_PUBLIC_HOST");
    copy_text(out, out_size,
              host && strstr(host, ".onion") ? host : "");
}

static cJSON *make_announcement(void)
{
    cJSON *obj = cJSON_CreateObject();
    if (!obj)
        return NULL;
    cJSON_AddStringToObject(obj, "app", "aroma-p2p");
    cJSON_AddNumberToObject(obj, "version", P2P_PROTOCOL_VERSION);
    cJSON_AddStringToObject(obj, "peerId", g_self_peer_id);
    cJSON_AddNumberToObject(obj, "userId", g_self_user_id);
    cJSON_AddStringToObject(obj, "name", g_self_display_name);
    cJSON_AddStringToObject(obj, "displayName", g_self_display_name);
    cJSON_AddStringToObject(obj, "username", g_self_username);
    cJSON_AddStringToObject(obj, "email", g_self_email);
    cJSON_AddStringToObject(obj, "presence", g_self_presence);
    cJSON_AddNumberToObject(obj, "port", g_tcp_port);
    cJSON_AddNumberToObject(obj, "voiceChannelId", g_self_voice_channel);
    cJSON_AddStringToObject(obj, "voiceSessionId", g_self_voice_session);
    cJSON_AddBoolToObject(obj, "selfMute", g_self_voice_mute);
    cJSON_AddBoolToObject(obj, "selfDeaf", g_self_voice_deaf);
    cJSON_AddBoolToObject(obj, "video", g_self_voice_video);
    ensure_e2ee_keypair();
    if (g_e2ee_pub_b64[0])
        cJSON_AddStringToObject(obj, "e2eePub", g_e2ee_pub_b64);
    return obj;
}

static void send_udp_text(const char *text, size_t len, const char *ip, int port)
{
    (void)text;
    (void)len;
    (void)ip;
    (void)port;
}

static void send_announcements(void)
{
    if (!g_self_peer_id[0] || g_udp_fd < 0)
        return;
    cJSON *obj = make_announcement();
    if (!obj)
        return;
    char *text = cJSON_PrintUnformatted(obj);
    cJSON_Delete(obj);
    if (!text)
        return;
    size_t len = strlen(text);
    send_udp_text(text, len, "255.255.255.255", g_discovery_port);
    send_udp_text(text, len, "127.0.0.1", g_discovery_port);
    for (int i = 0; i < P2P_MAX_PEERS; ++i) {
        P2PPeer *peer = &g_peers[i];
        if (peer->used && peer->online && peer->ip[0])
            send_udp_text(text, len, peer->ip, g_discovery_port);
    }
    const char *manual = getenv("AROMA_P2P_PEERS");
    if (manual && *manual) {
        char copy[512];
        copy_text(copy, sizeof(copy), manual);
        char *save = NULL;
        for (char *token = strtok_r(copy, ",", &save); token;
             token = strtok_r(NULL, ",", &save)) {
            while (*token == ' ')
                ++token;
            char ip[64];
            int port = g_discovery_port;
            char *colon = strchr(token, ':');
            if (colon) {
                size_t n = (size_t)(colon - token);
                if (n >= sizeof(ip))
                    n = sizeof(ip) - 1;
                memcpy(ip, token, n);
                ip[n] = '\0';
                int p = atoi(colon + 1);
                if (p > 0 && p < 65536)
                    port = p;
            } else {
                copy_text(ip, sizeof(ip), token);
            }
            send_udp_text(text, len, ip, port);
        }
    }
    cJSON_free(text);
}

static void maybe_connect_peer(P2PPeer *peer)
{
    if (!peer || peer->port <= 0 || !peer->ip[0])
        return;
    time_t now = time(NULL);
    if (peer->direct_hint && now - peer->last_seen > 30)
        peer->direct_hint = false;
    bool direct = peer->direct_hint;
    if (!peer_is_online(peer) && !direct)
        return;

    if (!direct && strcmp(g_self_peer_id, peer->peer_id) >= 0)
        return;
    conn_start_outgoing(peer);
}

static void handle_announcement(const char *data, size_t len,
                                const char *from_ip, int from_port)
{
    if (!data || len == 0 || !from_ip)
        return;
    cJSON *root = cJSON_ParseWithLength(data, len);
    if (!root)
        return;
    if (strcmp(jstr(root, "app", ""), "aroma-p2p") != 0) {
        cJSON_Delete(root);
        return;
    }
    const char *peer_id = jstr(root, "peerId", "");
    int uid = json_int(root, "userId", 0);
    if (!peer_id[0] || uid < 1 || strcmp(peer_id, g_self_peer_id) == 0) {
        cJSON_Delete(root);
        return;
    }
    P2PPeer *peer = peer_find_or_add(peer_id);
    if (!peer) {
        cJSON_Delete(root);
        return;
    }
    bool was_online = peer->online;
    peer_update_from_obj(peer, root, from_ip, 0);
    if (!peer->port)
        peer->port = P2P_TCP_PORT;
    cJSON_Delete(root);

    maybe_connect_peer(peer);

    time_t now = time(NULL);
    if (!was_online || now - peer->last_reply_sent >= 3) {
        peer->last_reply_sent = now;
        cJSON *reply = make_announcement();
        if (reply) {
            char *text = cJSON_PrintUnformatted(reply);
            cJSON_Delete(reply);
            if (text) {
                send_udp_text(text, strlen(text), from_ip,
                              from_port > 0 ? from_port : g_discovery_port);
                cJSON_free(text);
            }
        }
    }
}

static void poll_udp(void)
{
#if !defined(__EMSCRIPTEN__)
    if (g_udp_fd < 0)
        return;
    char buffer[8192];
    for (;;) {
        struct sockaddr_in from;
        socklen_t from_len = sizeof(from);
        ssize_t got = recvfrom(g_udp_fd, buffer, sizeof(buffer) - 1, 0,
                               (struct sockaddr *)&from, &from_len);
        if (got < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
                break;
            break;
        }
        buffer[got] = '\0';
        char ip[64];
        if (!inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip)))
            continue;
        handle_announcement(buffer, (size_t)got, ip, ntohs(from.sin_port));
    }
#endif
}

static void poll_listener(void)
{
#if !defined(__EMSCRIPTEN__)
    if (g_tcp_fd < 0)
        return;
    time_t now = time(NULL);
    if (g_accept_window_start == 0 ||
        now - g_accept_window_start >= P2P_ACCEPT_WINDOW_SECS) {
        g_accept_window_start = now;
        g_accept_window_count = 0;
    }
    for (int budget = 0; budget < P2P_ACCEPT_BUDGET_PER_TICK; ++budget) {
        if (g_accept_window_count >= P2P_MAX_ACCEPTS_PER_WINDOW)
            break;
        struct sockaddr_in from;
        socklen_t from_len = sizeof(from);
        int fd = accept(g_tcp_fd, (struct sockaddr *)&from, &from_len);
        if (fd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
                break;
            break;
        }
        g_accept_window_count++;
        set_nonblocking(fd);
        int yes = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
        setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &yes, sizeof(yes));
        char ip[64];
        if (!inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip)))
            copy_text(ip, sizeof(ip), "unknown");
        P2PConn *conn = conn_alloc(fd, ip, 0, false);
        if (!conn) {
            close(fd);
            continue;
        }
        conn_start_noise(conn);
    }
#endif
}

static void conn_consume_lines(P2PConn *conn)
{
    if (!conn || !conn->inbuf)
        return;
    size_t start = 0, scan = conn->inscan;
    for (;;) {
        char *newline = memchr(conn->inbuf + scan, '\n', conn->inlen - scan);
        if (!newline)
            break;
        char *buf = conn->inbuf;
        size_t line_len = (size_t)(newline - (buf + start));
        *newline = '\0';
        char *line = buf + start;
        start = scan = (size_t)(newline - buf) + 1;
        if (memchr(line, '\0', line_len) != NULL) {
            conn_close(conn);
            return;
        }
        time_t now = time(NULL);
        if (conn->msg_window_start != now) {
            conn->msg_window_start = now;
            conn->msg_window_count = 0;
        }
        int rate_limit = conn->e2ee_ready ? P2P_MAX_MSGS_PER_SEC
                                          : P2P_MAX_UNAUTH_MSGS_PER_SEC;
        if (++conn->msg_window_count > rate_limit) {
            p2p_log("SECURITY: per-connection message rate limit exceeded; closing");
            conn_close(conn);
            return;
        }

        conn_process_line(conn, line);
        if (!conn->used || conn->inbuf != buf)
            return;
    }
    if (start) {
        conn->inlen -= start;
        memmove(conn->inbuf, conn->inbuf + start, conn->inlen);
        conn->inbuf[conn->inlen] = '\0';
    }
    conn->inscan = conn->inlen;
}

static void poll_conns(void)
{
#if !defined(__EMSCRIPTEN__)
    for (int i = 0; i < P2P_MAX_CONNS; ++i) {
        P2PConn *conn = &g_conns[i];
        if (!conn->used)
            continue;
        if (conn->connecting) {
            struct pollfd pfd;
            pfd.fd = conn->fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            int ready = poll(&pfd, 1, 0);
            if (ready < 0) {
                if (errno == EINTR)
                    continue;
                if (p2p_debug_enabled())
                    fprintf(stderr, "[p2p] poll failed fd=%d errno=%d\n",
                            conn->fd, errno);
                conn_close(conn);
                continue;
            }
            if (ready == 0)
                continue;
            int err = 0;
            socklen_t len = sizeof(err);
            if (getsockopt(conn->fd, SOL_SOCKET, SO_ERROR, &err, &len) != 0)
                err = errno;
            if (err == 0) {
                if (p2p_debug_enabled())
                    fprintf(stderr, "[p2p] connected outgoing fd=%d\n", conn->fd);
                conn->connecting = false;
                conn_start_noise(conn);
            } else {
                if (p2p_debug_enabled())
                    fprintf(stderr, "[p2p] connect failed fd=%d err=%d\n",
                            conn->fd, err);
                conn_close(conn);
                continue;
            }
        }
        if (!conn->used)
            continue;
        if (!conn_flush(conn))
            continue;
        for (int budget = 0; budget < P2P_RECV_BUDGET_PER_TICK; ++budget) {
            char temp[8192];
            ssize_t got = recv(conn->fd, temp, sizeof(temp), 0);
            if (got > 0) {
                if (p2p_debug_enabled())
                    fprintf(stderr, "[p2p] recv %zd init=%d\n", got,
                            conn->initiated_by_us ? 1 : 0);
                if ((size_t)got > P2P_LINE_LIMIT ||
                    conn->inlen > P2P_LINE_LIMIT - (size_t)got) {
                    conn_close(conn);
                    break;
                }
                size_t need = conn->inlen + (size_t)got + 1;
                if (need > conn->incap) {
                    size_t cap = conn->incap ? conn->incap : 8192;
                    while (cap < need) {
                        if (cap > SIZE_MAX / 2) {
                            cap = need;
                            break;
                        }
                        cap *= 2;
                    }
                    if (!conn_can_grow_global_mem(conn->incap, cap)) {
                        conn_close(conn);
                        break;
                    }
                    char *grown = realloc(conn->inbuf, cap);
                    if (!grown) {
                        conn_close(conn);
                        break;
                    }
                    g_total_conn_mem += (cap - conn->incap);
                    conn->inbuf = grown;
                    conn->incap = cap;
                }
                memcpy(conn->inbuf + conn->inlen, temp, (size_t)got);
                conn->inlen += (size_t)got;
                conn->inbuf[conn->inlen] = '\0';
                conn->last_activity = conn->last_recv = time(NULL);
                conn_consume_lines(conn);
                if (!conn->used)
                    break;
                continue;
            }
            if (got == 0) {
                conn_close(conn);
                break;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
                break;
            if (p2p_debug_enabled())
                fprintf(stderr, "[p2p] recv error init=%d errno=%d\n",
                        conn->initiated_by_us ? 1 : 0, errno);
            conn_close(conn);
            break;
        }
    }
#endif
}


static void keep_alive(void)
{
    time_t now = time(NULL);
    for (int i = 0; i < P2P_MAX_CONNS; ++i) {
        P2PConn *c = &g_conns[i];
        if (!c->used)
            continue;
        int hs_timeout = strstr(c->ip, ".onion") ? P2P_ONION_HANDSHAKE_TIMEOUT
                                                 : P2P_HANDSHAKE_TIMEOUT;
        if (c->connecting && now - c->opened_at > P2P_CONNECT_TIMEOUT) {
            conn_close(c);
        } else if (c->hello_received ? now - c->last_recv > 40
                                     : now - c->opened_at > hs_timeout) {
            conn_close(c);
        } else if (c->hello_received && now - c->last_ping >= 10) {
            c->last_ping = now;
            cJSON *ping = cJSON_CreateObject();
            cJSON_AddStringToObject(ping, "type", "ping");
            cJSON_AddStringToObject(ping, "presence", g_self_presence);
            conn_send_json(c, ping);
            cJSON_Delete(ping);
        }
    }
}


static void dial_friends(void)
{
    cJSON *known = NULL;
    cJSON_ArrayForEach(known, ensure_array(g_store, "knownPeers")) {
        const char *id = jstr(known, "peerId", "");
        const char *host = jstr(known, "host", "");
        int uid = json_int(known, "userId", 0);

        bool wanted = is_friend(uid) ||
            friend_entry_find(ensure_array(g_store, "outgoing"), uid) != NULL;
        if (!strstr(host, ".onion") || !wanted || conn_find_by_peer(id))
            continue;
        conn_start_outgoing_address(host, P2P_ONION_PORT);
    }
}

static void network_cleanup(void)
{
    time_t now = time(NULL);
    for (int i = 0; i < P2P_MAX_PEERS; ++i) {
        P2PPeer *peer = &g_peers[i];
        if (!peer->used || !peer->online)
            continue;
        if (now - peer->last_seen > P2P_PEER_TIMEOUT) {
            peer->online = false;
            if (peer->voice_channel_id != 0) {
                peer->voice_channel_id = 0;
                peer->voice_session_id[0] = '\0';
                peer->self_mute = false;
                peer->self_deaf = false;
                peer->video = false;
                g_event_flags |= P2P_EVENT_VOICE;
            }
            g_event_flags |= P2P_EVENT_PRESENCE | P2P_EVENT_CHANNELS;
        }
    }
    for (int i = 0; i < P2P_MAX_PENDING_SIGNALS; ++i) {
        P2PPendingSignal *sig = &g_pending_signals[i];
        if (sig->used && now - sig->created_at > 12) {
            free(sig->payload);
            memset(sig, 0, sizeof(*sig));
        }
    }
}

bool p2p_take_friend_request(int *request_id, char *name, size_t name_size)
{
    if (!g_store)
        return false;
    cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, ensure_array(g_store, "incoming")) {
        if (json_int(entry, "notified", 0))
            continue;
        jset_int(entry, "notified", 1);
        save_store();
        cJSON *user = cJSON_GetObjectItemCaseSensitive(entry, "user");
        *request_id = json_int(entry, "id", 0);
        copy_text(name, name_size, jstr(user, "displayName", "Someone"));
        return true;
    }
    return false;
}

int p2p_poll(P2PClient *client)
{
    if (client && client->ready && g_identity) {
        if (!g_network_ready)
            network_init();
    }
    if (g_network_ready) {
        time_t now = time(NULL);
        if (now - g_last_announce >= 1) {
            g_last_announce = now;
            send_announcements();
        }
        for (int i = 0; i < P2P_MAX_PEERS; ++i) {
            if (g_peers[i].used)
                maybe_connect_peer(&g_peers[i]);
        }
        if (now - g_last_server_dial >= 5) {
            g_last_server_dial = now;
            dial_servers();
            dial_friends();
        }
        poll_udp();
        poll_listener();
        poll_conns();
        download_tick();
        if (now - g_last_cleanup >= 2) {
            g_last_cleanup = now;
            keep_alive();
            network_cleanup();
        }
    }
    flush_store();
    int flags = g_event_flags;
    g_event_flags = 0;
    return flags;
}

bool p2p_take_typing(int *channel_id, char *name, size_t name_size)
{
    if (!g_typing_pending)
        return false;
    g_typing_pending = false;
    if (channel_id)
        *channel_id = g_last_typing_channel;
    if (name && name_size > 0)
        copy_text(name, name_size, g_last_typing_name);
    return true;
}

void p2p_pump_voice(P2PClient *client, void *rtc_ptr)
{
    (void)client;
    if (!rtc_ptr)
        return;
    AromaWebRtc *rtc = (AromaWebRtc *)rtc_ptr;
#if !defined(__EMSCRIPTEN__)
    pump_voice_audio();
#endif

    char *incoming = NULL;
    while ((incoming = incoming_signal_pop()) != NULL) {
        (void)aroma_webrtc_push_signal(rtc, incoming);
        free(incoming);
    }

    static char *signal_buffer = NULL;
    if (!signal_buffer)
        signal_buffer = malloc(P2P_SIGNAL_LIMIT);
    if (signal_buffer) {
        for (;;) {
            int n = aroma_webrtc_pop_outgoing_signal(rtc, signal_buffer,
                                                     P2P_SIGNAL_LIMIT);
            if (n <= 0)
                break;
            cJSON *body = cJSON_ParseWithLength(signal_buffer, (size_t)n);
            if (!body)
                continue;
            int target_uid = json_int(body, "targetUserId", 0);
            if (target_uid < 1) {
                cJSON_Delete(body);
                continue;
            }
            cJSON *envelope = cJSON_CreateObject();
            if (!envelope) {
                cJSON_Delete(body);
                continue;
            }
            cJSON_AddStringToObject(envelope, "type", "voice_signal");
            cJSON_AddNumberToObject(envelope, "targetUserId", target_uid);
            cJSON_AddNumberToObject(envelope, "fromUserId", g_self_user_id);
            cJSON_AddNumberToObject(envelope, "channelId",
                                    json_int(body, "channelId", 0));
            const char *kind = jstr(body, "type", "");
            cJSON_AddStringToObject(envelope, "signalType", kind);
            const cJSON *sdp = cJSON_GetObjectItemCaseSensitive(body, "sdp");
            if (sdp)
                cJSON_AddItemToObject(envelope, "sdp", cJSON_Duplicate(sdp, true));
            const cJSON *cand =
                cJSON_GetObjectItemCaseSensitive(body, "candidate");
            if (cand)
                cJSON_AddItemToObject(envelope, "candidate",
                                      cJSON_Duplicate(cand, true));
            char *payload = cJSON_PrintUnformatted(envelope);
            cJSON_Delete(envelope);
            cJSON_Delete(body);
            if (!payload)
                continue;
            P2PPeer *peer = peer_find_by_user_id(target_uid);
            bool sent = false;
            if (peer) {
                P2PConn *conn = conn_find_by_peer(peer->peer_id);
                if (conn) {
                    cJSON *env = cJSON_Parse(payload);
                    if (env) {
                        sent = conn_send_json(conn, env);
                        cJSON_Delete(env);
                    }
                }
            }
            if (!sent)
                pending_signal_queue(target_uid, peer ? peer->peer_id : "",
                                     payload);
            cJSON_free(payload);
        }
    }

    for (int i = 0; i < P2P_MAX_PENDING_SIGNALS; ++i) {
        P2PPendingSignal *sig = &g_pending_signals[i];
        if (!sig->used)
            continue;
        P2PPeer *peer = NULL;
        if (sig->target_peer_id[0])
            peer = peer_find_by_id(sig->target_peer_id);
        if (!peer && sig->target_user_id > 0)
            peer = peer_find_by_user_id(sig->target_user_id);
        P2PConn *conn = peer ? conn_find_by_peer(peer->peer_id) : NULL;
        if (!conn)
            continue;
        cJSON *env = cJSON_Parse(sig->payload);
        if (env) {
            if (conn_send_json(conn, env)) {
                cJSON_Delete(env);
                free(sig->payload);
                memset(sig, 0, sizeof(*sig));
                continue;
            }
            cJSON_Delete(env);
        }
    }

    if (g_self_voice_channel > 0) {
        cJSON *participants = voice_participants_array(g_self_voice_channel);
        char *json = participants ? cJSON_PrintUnformatted(participants) : NULL;
        cJSON_Delete(participants);
        if (json &&
            (!g_voice_participants_cache ||
             strcmp(g_voice_participants_cache, json) != 0)) {
            (void)aroma_webrtc_sync_participants(rtc, json);
            free(g_voice_participants_cache);
            g_voice_participants_cache = json;
            json = NULL;
        }
        free(json);
    } else if (g_voice_participants_cache) {
        free(g_voice_participants_cache);
        g_voice_participants_cache = NULL;
    }
}


static bool array_remove_pointer(cJSON *array, cJSON *item)
{
    if (!cJSON_IsArray(array) || !item)
        return false;
    cJSON *detached = cJSON_DetachItemViaPointer(array, item);
    if (!detached)
        return false;
    cJSON_Delete(detached);
    return true;
}

static cJSON *self_friend_user(void)
{
    cJSON *user = user_public_self();
    if (user)
        cJSON_AddStringToObject(user, "peerId", g_self_peer_id);
    return user;
}

static cJSON *known_peer_user_object(const cJSON *known)
{
    if (!known)
        return NULL;
    cJSON *user = cJSON_CreateObject();
    if (!user)
        return NULL;
    cJSON_AddNumberToObject(user, "id", json_int(known, "userId", 0));
    cJSON_AddStringToObject(user, "displayName",
                            jstr(known, "displayName", "User"));
    cJSON_AddStringToObject(user, "username", jstr(known, "username", ""));
    cJSON_AddStringToObject(user, "presence",
                            presence_for_user(json_int(known, "userId", 0),
                                              jstr(known, "peerId", "")));
    cJSON_AddStringToObject(user, "peerId", jstr(known, "peerId", ""));
    return user;
}

static void send_friend_accept(P2PConn *conn, int request_id)
{
    if (!conn)
        return;
    cJSON *accept = cJSON_CreateObject();
    if (!accept)
        return;
    cJSON_AddStringToObject(accept, "type", "friend_accept");
    cJSON_AddNumberToObject(accept, "requestId", request_id);
    cJSON *self_user = self_friend_user();
    if (self_user)
        cJSON_AddItemToObject(accept, "user", self_user);
    conn_send_json(conn, accept);
    cJSON_Delete(accept);
}

static void handle_friend_request(P2PConn *conn, cJSON *root)
{
    int request_id = json_int(root, "requestId", 0);
    const cJSON *user = cJSON_GetObjectItemCaseSensitive(root, "user");
    if (!conn || !cJSON_IsObject(user) || request_id < 1)
        return;
    int uid = conn->user_id;
    if (json_int(user, "id", uid) != uid)
        return;
    if (conn_is_friend(conn)) {
        send_friend_accept(conn, request_id);
        return;
    }


    cJSON *old = NULL;
    cJSON_ArrayForEach(old, ensure_array(g_store, "declined")) {
        if (json_int(old, "userId", 0) == uid &&
            strcmp(jstr(old, "createdAt", ""), jstr(root, "createdAt", "")) == 0) {
            cJSON *decline = cJSON_CreateObject();
            cJSON_AddStringToObject(decline, "type", "friend_decline");
            cJSON_AddNumberToObject(decline, "requestId", request_id);
            conn_send_json(conn, decline);
            cJSON_Delete(decline);
            return;
        }
    }

    cJSON *incoming = ensure_array(g_store, "incoming");
    cJSON *existing = request_of_conn(incoming, conn);
    if (!existing) {
        cJSON *entry = cJSON_CreateObject();
        if (entry) {
            cJSON_AddNumberToObject(entry, "id", store_next_id());
            cJSON_AddNumberToObject(entry, "remoteId", request_id);
            char created[32];
            now_iso(created, sizeof(created));
            cJSON_AddStringToObject(entry, "createdAt",
                                    jstr(root, "createdAt", created));
            cJSON *copy = cJSON_Duplicate(user, true);
            if (copy) {
                jset_int(copy, "id", uid);
                jset_str(copy, "peerId", conn->peer_id);
                cJSON_AddItemToObject(entry, "user", copy);
            }
            cJSON_AddItemToArray(incoming, entry);
            g_store_dirty = true;
            g_event_flags |= P2P_EVENT_FRIENDS;
        }
    }
    cJSON *outgoing = ensure_array(g_store, "outgoing");
    cJSON *pending = request_of_conn(outgoing, conn);
    if (pending) {
        cJSON *pending_user = cJSON_GetObjectItemCaseSensitive(pending, "user");
        if (pending_user) {
            cJSON *copy = cJSON_Duplicate(pending_user, true);
            if (copy)
                jset_str(copy, "peerId", conn->peer_id);
            array_remove_pointer(outgoing, pending);
            friend_add_from_user(copy);
            cJSON_Delete(copy);
            send_friend_accept(conn, request_id);
        }
    }
    save_store();
}

static void handle_friend_accept(P2PConn *conn, cJSON *root)
{
    if (!conn)
        return;
    const cJSON *user = cJSON_GetObjectItemCaseSensitive(root, "user");
    /* Only an answer to a request we actually sent to this peer counts. */
    cJSON *outgoing = ensure_array(g_store, "outgoing");
    cJSON *pending = request_of_conn(outgoing, conn);
    if (!pending || !cJSON_IsObject(user))
        return;
    cJSON *copy = cJSON_Duplicate(user, true);
    if (!copy)
        return;
    jset_int(copy, "id", conn->user_id);
    jset_str(copy, "peerId", conn->peer_id);
    array_remove_pointer(outgoing, pending);
    cJSON *incoming = ensure_array(g_store, "incoming");
    cJSON *inc = request_of_conn(incoming, conn);
    if (inc)
        array_remove_pointer(incoming, inc);
    friend_add_from_user(copy);
    cJSON_Delete(copy);
    save_store();
}

static void handle_friend_decline(P2PConn *conn, cJSON *root)
{
    (void)root;
    if (!conn)
        return;
    cJSON *list = ensure_array(g_store, "outgoing");
    cJSON *pending = request_of_conn(list, conn);
    if (pending) {
        array_remove_pointer(list, pending);
        g_store_dirty = true;
        g_event_flags |= P2P_EVENT_FRIENDS;
        save_store();
    }
}

static void handle_friend_cancel(P2PConn *conn, cJSON *root)
{
    (void)root;
    if (!conn)
        return;
    cJSON *list = ensure_array(g_store, "incoming");
    cJSON *pending = request_of_conn(list, conn);
    if (pending) {
        array_remove_pointer(list, pending);
        g_store_dirty = true;
        g_event_flags |= P2P_EVENT_FRIENDS;
        save_store();
    }
}

static void handle_friend_remove(P2PConn *conn, cJSON *root)
{
    (void)root;
    if (!conn || !conn_is_friend(conn))
        return;
    cJSON *friends = ensure_array(g_store, "friends");
    cJSON *entry = friend_entry_find(friends, conn->user_id);
    if (entry) {
        array_remove_pointer(friends, entry);
        dm_set_hidden(conn->user_id, true);
        g_store_dirty = true;
        g_event_flags |= P2P_EVENT_FRIENDS;
        save_store();
    }
}

static void send_friend_request_message(const char *peer_id, int request_id,
                                        const char *created_at,
                                        const char *invite_token)
{
    if (!peer_id || !peer_id[0])
        return;
    cJSON *msg = cJSON_CreateObject();
    if (!msg)
        return;
    cJSON_AddStringToObject(msg, "type", "friend_request");
    cJSON_AddNumberToObject(msg, "requestId", request_id);
    cJSON_AddStringToObject(msg, "createdAt", created_at ? created_at : "");
    if (invite_token && invite_token[0])
        cJSON_AddStringToObject(msg, "inviteToken", invite_token);
    cJSON *self_user = self_friend_user();
    if (self_user)
        cJSON_AddItemToObject(msg, "user", self_user);
    send_json_to_peer(peer_id, msg);
    cJSON_Delete(msg);
}

static void send_pending_friend_requests_to_conn(P2PConn *conn)
{
    if (!conn || !conn->hello_received)
        return;
    cJSON *outgoing = ensure_array(g_store, "outgoing");
    cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, outgoing) {
        cJSON *user = cJSON_GetObjectItemCaseSensitive(entry, "user");
        if (!cJSON_IsObject(user))
            continue;
        int uid = json_int(user, "id", 0);
        const char *peer_id = jstr(user, "peerId", "");
        if (uid != conn->user_id &&
            (!peer_id[0] || strcmp(peer_id, conn->peer_id) != 0))
            continue;
        send_friend_request_message(conn->peer_id,
                                    json_int(entry, "id", 0),
                                    jstr(entry, "createdAt", ""),
                                    jstr(entry, "inviteToken", ""));
    }
}


static cJSON *guild_meta_brief(cJSON *guild)
{
    cJSON *meta = cJSON_CreateObject();
    if (!meta || !guild)
        return meta;
    cJSON_AddNumberToObject(meta, "id", json_int(guild, "id", 0));
    cJSON_AddStringToObject(meta, "name", jstr(guild, "name", "Server"));
    cJSON_AddStringToObject(meta, "description",
                            jstr(guild, "description", ""));
    cJSON_AddStringToObject(meta, "iconColor",
                            jstr(guild, "iconColor", "#FFB68C"));
    cJSON_AddNumberToObject(meta, "permissions", json_int(guild, "permissions", 31));
    cJSON_AddBoolToObject(meta, "discoverable",
                          jbool(guild, "discoverable", true));
    cJSON_AddBoolToObject(meta, "owner", jbool(guild, "owner", true));
    return meta;
}

static cJSON *channel_meta_brief(cJSON *channel)
{
    cJSON *meta = cJSON_CreateObject();
    if (!meta || !channel)
        return meta;
    cJSON_AddNumberToObject(meta, "id", json_int(channel, "id", 0));
    cJSON_AddNumberToObject(meta, "guildId", json_int(channel, "guildId", 0));
    cJSON_AddStringToObject(meta, "name", jstr(channel, "name", "channel"));
    cJSON_AddStringToObject(meta, "topic", jstr(channel, "topic", ""));
    cJSON_AddStringToObject(meta, "kind", jstr(channel, "kind", "text"));
    cJSON_AddStringToObject(meta, "category", jstr(channel, "category", ""));
    cJSON_AddNumberToObject(meta, "position", json_int(channel, "position", 0));
    return meta;
}

static cJSON *make_channel_envelope(cJSON *channel, bool is_dm, cJSON *owner,
                                    const char *type)
{
    cJSON *env = cJSON_CreateObject();
    if (!env)
        return NULL;
    cJSON_AddStringToObject(env, "type", type);
    cJSON_AddNumberToObject(env, "channelId", json_int(channel, "id", 0));
    if (is_dm) {
        cJSON_AddBoolToObject(env, "direct", true);
        cJSON_AddItemToObject(env, "dm", dm_meta_payload(channel));
    } else {
        cJSON_AddBoolToObject(env, "direct", false);
        cJSON_AddNumberToObject(env, "guildId", json_int(owner, "id", 0));
        cJSON_AddItemToObject(env, "guild", guild_meta_brief(owner));
        cJSON_AddItemToObject(env, "channel", channel_meta_brief(channel));
    }
    return env;
}

static void broadcast_channel_envelope(cJSON *channel, bool is_dm, cJSON *owner,
                                       cJSON *env)
{
    if (!env)
        return;
    if (is_dm) {
        const char *peer_id = jstr(channel, "peerPeerId", "");
        if (peer_id[0])
            send_json_to_peer(peer_id, env);
    } else {
        (void)owner;
        broadcast_json(env, NULL);
    }
}


static int split_route(const char *path, char tokens[][64], int max_tokens)
{
    if (!path || !path[0])
        return 0;
    int count = 0;
    const char *p = path;
    while (*p == '/')
        ++p;
    while (*p && count < max_tokens) {
        const char *start = p;
        while (*p && *p != '/')
            ++p;
        size_t len = (size_t)(p - start);
        if (len == 0 || len >= 64)
            return -1;
        memcpy(tokens[count], start, len);
        tokens[count][len] = '\0';
        ++count;
        while (*p == '/')
            ++p;
    }
    return count;
}

static int parse_int_token(const char *token)
{
    if (!token || !token[0])
        return -1;
    long value = 0;
    for (const char *p = token; *p; ++p) {
        if (*p < '0' || *p > '9')
            return -1;
        value = value * 10 + (*p - '0');
        if (value > 2147483647L)
            return -1;
    }
    return (int)value;
}

static int query_int_value(const char *query, const char *key, int def)
{
    if (!query || !query[0] || !key)
        return def;
    size_t key_len = strlen(key);
    const char *p = query;
    while (*p) {
        if (strncmp(p, key, key_len) == 0 && p[key_len] == '=') {
            int value = atoi(p + key_len + 1);
            return value > 0 ? value : def;
        }
        const char *amp = strchr(p, '&');
        if (!amp)
            break;
        p = amp + 1;
    }
    return def;
}

static void trim_copy(char *out, size_t out_size, const char *input)
{
    if (!out || out_size == 0)
        return;
    if (!input)
        input = "";
    while (*input && isspace((unsigned char)*input))
        ++input;
    size_t len = strlen(input);
    while (len > 0 && isspace((unsigned char)input[len - 1]))
        --len;
    if (len >= out_size)
        len = out_size - 1;
    memcpy(out, input, len);
    out[len] = '\0';
}

typedef struct FriendQrInfo {
    char peer_id[64];
    int user_id;
    char display_name[64];
    char username[64];
    char about[96];
    char accent_color[16];
    char host[64];
    int port;
    char token[64];
    char pub_b64[48]; /* standard base64 of the X25519 identity key */
} FriendQrInfo;

static bool is_ipv4_literal(const char *text)
{
    if (!text || !text[0])
        return false;
    int a = 0, b = 0, c = 0, d = 0;
    char extra = '\0';
    if (sscanf(text, "%d.%d.%d.%d%c", &a, &b, &c, &d, &extra) != 4)
        return false;
    return a >= 0 && a <= 255 && b >= 0 && b <= 255 && c >= 0 && c <= 255 &&
           d >= 0 && d <= 255;
}

static bool is_valid_host_token(const char *text)
{
    if (!text || !text[0])
        return false;
    size_t len = strlen(text);
    if (len == 0 || len > 253)
        return false;
    for (const unsigned char *p = (const unsigned char *)text; *p; ++p) {
        if (isalnum(*p) || *p == '.' || *p == '-' || *p == '_' || *p == ':')
            continue;
        return false;
    }
    return true;
}

static bool url_encode_component(const char *input, char *out,
                                 size_t out_size)
{
    if (!out || out_size == 0)
        return false;
    out[0] = '\0';
    if (!input)
        return true;
    size_t used = 0;
    static const char hex[] = "0123456789ABCDEF";
    for (const unsigned char *p = (const unsigned char *)input; *p; ++p) {
        unsigned char c = *p;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            if (used + 1 >= out_size)
                return false;
            out[used++] = (char)c;
        } else {
            if (used + 3 >= out_size)
                return false;
            out[used++] = '%';
            out[used++] = hex[c >> 4];
            out[used++] = hex[c & 0x0f];
        }
    }
    out[used] = '\0';
    return true;
}

static int hex_digit_value(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static bool url_decode_component(const char *input, size_t input_len,
                                 char *out, size_t out_size)
{
    if (!out || out_size == 0)
        return false;
    out[0] = '\0';
    if (!input)
        return true;
    size_t used = 0;
    for (size_t i = 0; i < input_len; ++i) {
        char c = input[i];
        unsigned char decoded = (unsigned char)c;
        if (c == '%' && i + 2 < input_len) {
            int hi = hex_digit_value(input[i + 1]);
            int lo = hex_digit_value(input[i + 2]);
            if (hi >= 0 && lo >= 0) {
                decoded = (unsigned char)((hi << 4) | lo);
                i += 2;
            }
        } else if (c == '+') {
            decoded = ' ';
        }
        if (used + 1 >= out_size)
            return false;
        out[used++] = (char)decoded;
    }
    out[used] = '\0';
    return true;
}

static bool parse_friend_qr_payload(const char *payload, FriendQrInfo *info)
{
    if (!payload || !info)
        return false;
    memset(info, 0, sizeof(*info));
    char trimmed[1024];
    trim_copy(trimmed, sizeof(trimmed), payload);
    const char *prefix = "aroma://friend";
    size_t prefix_len = strlen(prefix);
    if (strncasecmp(trimmed, prefix, prefix_len) != 0)
        return false;
    const char *cursor = trimmed + prefix_len;
    if (*cursor == '/')
        ++cursor;
    if (*cursor != '?')
        return false;
    ++cursor;
    while (*cursor) {
        const char *amp = strchr(cursor, '&');
        size_t part_len = amp ? (size_t)(amp - cursor) : strlen(cursor);
        const char *eq = memchr(cursor, '=', part_len);
        size_t key_len = eq ? (size_t)(eq - cursor) : part_len;
        char key[32];
        if (key_len >= sizeof(key))
            key_len = sizeof(key) - 1;
        memcpy(key, cursor, key_len);
        key[key_len] = '\0';
        char raw_value[512];
        if (eq) {
            size_t value_len = part_len - key_len - 1;
            if (value_len >= sizeof(raw_value))
                value_len = sizeof(raw_value) - 1;
            memcpy(raw_value, eq + 1, value_len);
            raw_value[value_len] = '\0';
        } else {
            raw_value[0] = '\0';
        }
        char value[512];
        if (!url_decode_component(raw_value, strlen(raw_value), value,
                                  sizeof(value)))
            value[0] = '\0';
        if (strcasecmp(key, "p") == 0 || strcasecmp(key, "peer") == 0 ||
            strcasecmp(key, "peerId") == 0) {
            copy_text(info->peer_id, sizeof(info->peer_id), value);
        } else if (strcasecmp(key, "u") == 0 ||
                   strcasecmp(key, "uid") == 0 ||
                   strcasecmp(key, "userId") == 0) {
            char *end = NULL;
            long uid = strtol(value, &end, 10);
            if (end && end != value && *end == '\0' && uid > 0 &&
                uid <= 2147483647L)
                info->user_id = (int)uid;
        } else if (strcasecmp(key, "n") == 0 ||
                   strcasecmp(key, "name") == 0 ||
                   strcasecmp(key, "displayName") == 0) {
            copy_text(info->display_name, sizeof(info->display_name), value);
        } else if (strcasecmp(key, "m") == 0 ||
                   strcasecmp(key, "user") == 0 ||
                   strcasecmp(key, "username") == 0) {
            copy_text(info->username, sizeof(info->username), value);
        } else if (strcasecmp(key, "a") == 0 ||
                   strcasecmp(key, "about") == 0) {
            copy_text(info->about, sizeof(info->about), value);
        } else if (strcasecmp(key, "c") == 0 ||
                   strcasecmp(key, "color") == 0 ||
                   strcasecmp(key, "accentColor") == 0) {
            if (value[0] == '#' && strlen(value) == 7)
                copy_text(info->accent_color, sizeof(info->accent_color),
                          value);
        } else if (strcasecmp(key, "h") == 0 ||
                   strcasecmp(key, "host") == 0) {
            copy_text(info->host, sizeof(info->host), value);
        } else if (strcasecmp(key, "t") == 0 ||
                   strcasecmp(key, "port") == 0) {
            int port = atoi(value);
            if (port > 0 && port < 65536)
                info->port = port;
        } else if (strcasecmp(key, "k") == 0 ||
                   strcasecmp(key, "token") == 0 ||
                   strcasecmp(key, "inviteToken") == 0) {
            copy_text(info->token, sizeof(info->token), value);
        }
        if (strcasecmp(key, "pk") == 0 && strlen(value) == 43) {
            /* base64url without padding -> standard base64 */
            for (int i = 0; i < 43; ++i)
                info->pub_b64[i] = value[i] == '-' ? '+'
                                   : value[i] == '_' ? '/' : value[i];
            info->pub_b64[43] = '=';
            info->pub_b64[44] = '\0';
        }
        if (!amp)
            break;
        cursor = amp + 1;
    }
    if (!info->peer_id[0] || info->user_id < 1)
        return false;
    if (info->host[0] && !is_valid_host_token(info->host))
        info->host[0] = '\0';
    if (!info->host[0])
        info->port = 0;
    return true;
}

static bool format_friend_qr_payload(char *out, size_t out_size,
                                     const char *encoded_name,
                                     const char *encoded_username,
                                     const char *encoded_about,
                                     const char *accent_color,
                                     const char *host, int port)
{
    if (!out || out_size == 0)
        return false;
    char host_part[96] = "";
    if (host && host[0] && port > 0) {
        snprintf(host_part, sizeof(host_part), "&h=%s&t=%d", host, port);
    }
    char token[32] = "";
    copy_text(token, sizeof(token), jstr(g_identity, "friendToken", ""));
    char name_part[128] = "";
    if (encoded_name && encoded_name[0])
        snprintf(name_part, sizeof(name_part), "&n=%s", encoded_name);
    char user_part[128] = "";
    if (encoded_username && encoded_username[0])
        snprintf(user_part, sizeof(user_part), "&m=%s", encoded_username);
    char about_part[160] = "";
    if (encoded_about && encoded_about[0])
        snprintf(about_part, sizeof(about_part), "&a=%s", encoded_about);
    char color_part[24] = "";
    if (accent_color && accent_color[0] == '#' && strlen(accent_color) == 7)
        snprintf(color_part, sizeof(color_part), "&c=%s", accent_color);
    ensure_e2ee_keypair();
    if (strlen(g_e2ee_pub_b64) != 44)
        return false;
    char pk[44];
    for (int i = 0; i < 43; ++i) {
        char c = g_e2ee_pub_b64[i];
        pk[i] = c == '+' ? '-' : c == '/' ? '_' : c;
    }
    pk[43] = '\0';
    int written = snprintf(
        out, out_size, "aroma://friend?v=1&p=%s&u=%d%s%s%s%s%s&k=%s&pk=%s",
        g_self_peer_id, g_self_user_id, name_part, user_part, about_part,
        color_part, host_part, token, pk);
    return written > 0 && (size_t)written < out_size && (size_t)written <= 210;
}

static bool build_friend_qr_payload(char *out, size_t out_size)
{
    if (!out || out_size == 0 || !g_identity)
        return false;
    ensure_friend_token();
    if (!g_network_ready)
        network_init();
    char host[64] = "";
    int port = g_tcp_port > 0 ? g_tcp_port : P2P_TCP_PORT;
    const char *public_host = getenv("AROMA_P2P_PUBLIC_HOST");
    const char *public_port = getenv("AROMA_P2P_PUBLIC_PORT");
    if (public_port && public_port[0]) {
        int p = atoi(public_port);
        if (p > 0 && p < 65536)
            port = p;
    }
    get_advertised_host(host, sizeof(host));
    if (!is_valid_host_token(host) || strcmp(host, "0.0.0.0") == 0) {
        host[0] = '\0';
        port = 0;
    }

    if (host[0] && strcmp(host, "127.0.0.1") == 0 &&
        !(public_host && public_host[0])) {
        host[0] = '\0';
        port = 0;
    }
    if (!host[0])
        port = 0;

    char name_raw[25];
    snprintf(name_raw, sizeof(name_raw), "%.24s", g_self_display_name);
    char user_raw[17];
    snprintf(user_raw, sizeof(user_raw), "%.16s", g_self_username);
    char about_raw[41];
    snprintf(about_raw, sizeof(about_raw), "%.40s", g_self_about);
    char encoded_name[128];
    char encoded_user[128];
    char encoded_about[160];
    url_encode_component(name_raw, encoded_name, sizeof(encoded_name));
    url_encode_component(user_raw, encoded_user, sizeof(encoded_user));
    url_encode_component(about_raw, encoded_about, sizeof(encoded_about));
    const char *accent = g_self_accent_color;
    if (format_friend_qr_payload(out, out_size, encoded_name, encoded_user,
                                 encoded_about, accent, host, port))
        return true;
    if (format_friend_qr_payload(out, out_size, encoded_name, encoded_user,
                                 "", accent, host, port))
        return true;
    if (format_friend_qr_payload(out, out_size, encoded_name, "", "", accent,
                                 host, port))
        return true;
    snprintf(name_raw, sizeof(name_raw), "%.10s", g_self_display_name);
    url_encode_component(name_raw, encoded_name, sizeof(encoded_name));
    if (format_friend_qr_payload(out, out_size, encoded_name, "", "", accent,
                                 host, port))
        return true;
    if (format_friend_qr_payload(out, out_size, "", "", "", accent, host,
                                 port))
        return true;
    return format_friend_qr_payload(out, out_size, "", "", "", "", host, port);
}

static void derive_username(const char *email, const char *display_name,
                            char *out, size_t out_size)
{
    if (!out || out_size == 0)
        return;
    out[0] = '\0';
    char source[128];
    source[0] = '\0';
    const char *at = email ? strchr(email, '@') : NULL;
    if (at && at != email) {
        size_t len = (size_t)(at - email);
        if (len >= sizeof(source))
            len = sizeof(source) - 1;
        memcpy(source, email, len);
        source[len] = '\0';
    } else if (display_name) {
        copy_text(source, sizeof(source), display_name);
    }
    size_t used = 0;
    for (const unsigned char *p = (const unsigned char *)source;
         *p && used + 1 < out_size && used < 32; ++p) {
        unsigned char c = *p;
        if (isalnum(c)) {
            out[used++] = (char)tolower(c);
        } else if (c == '.' || c == '_' || c == '-') {
            out[used++] = (char)c;
        } else if (c == ' ' && used > 0 && out[used - 1] != '_') {
            out[used++] = '_';
        }
    }
    out[used] = '\0';
    if (!out[0])
        copy_text(out, out_size, "user");
}

static void default_display_name(const char *email, char *out, size_t out_size)
{
    if (!out || out_size == 0)
        return;
    out[0] = '\0';
    const char *at = email ? strchr(email, '@') : NULL;
    char source[64];
    source[0] = '\0';
    if (at && at != email) {
        size_t len = (size_t)(at - email);
        if (len >= sizeof(source))
            len = sizeof(source) - 1;
        memcpy(source, email, len);
        source[len] = '\0';
    }
    for (char *p = source; *p; ++p) {
        if (*p == '.' || *p == '_' || *p == '-')
            *p = ' ';
    }
    size_t len = strlen(source);
    while (len > 0 && source[len - 1] == ' ')
        source[--len] = '\0';
    if (source[0])
        source[0] = (char)toupper((unsigned char)source[0]);
    copy_text(out, out_size, source[0] ? source : "Aroma User");
}


static unsigned long long device_fingerprint(void)
{
    /* Random per identity, so accounts on one machine cannot be linked. */
    unsigned char b[6] = {0};
    (void)e2ee_random_bytes(b, sizeof(b));
    unsigned long long h = 0;
    for (int i = 0; i < 6; ++i)
        h = h << 8 | b[i];
    return h;
}


static bool make_peer_id(char *out, size_t out_size)
{
    char host[80];
    get_advertised_host(host, sizeof(host));
#if !defined(__EMSCRIPTEN__)
    if (!host[0] && g_tcp_port > 0) {
        if (nat_status(NULL) == NAT_FAILED) {
            nat_close();
            nat_open(g_tcp_port);
        }
        nat_wait_address(300);
        get_advertised_host(host, sizeof(host));
    }
    if (!host[0])
        return false;
#else
    if (!host[0])
        random_hex(host, sizeof(host), 10);
#endif
    snprintf(out, out_size, "%012llx-%.20s", device_fingerprint(), host);
    return true;
}


static cJSON *api_auth(P2PClient *client, const cJSON *body)
{
    char name[64], wanted[40], username[40], about[160], accent[16];
    trim_copy(name, sizeof(name), jstr(body, "name", ""));
    trim_copy(wanted, sizeof(wanted), jstr(body, "username", ""));
    trim_copy(about, sizeof(about), jstr(body, "about", ""));
    trim_copy(accent, sizeof(accent), jstr(body, "accentColor", "#FFB68C"));
    if (!name[0]) {
        set_error(client, "Enter the name people will see.");
        return NULL;
    }
    if (accent[0] != '#' || strlen(accent) != 7)
        copy_text(accent, sizeof(accent), "#FFB68C");
    derive_username(NULL, wanted[0] ? wanted : name, username,
                    sizeof(username));
    network_init();
    if (!g_identity) {
        char peer_id[64];
        if (!make_peer_id(peer_id, sizeof(peer_id))) {
            set_error(client, "Tor is still starting. Try again in a moment.");
            return NULL;
        }
        g_identity = cJSON_CreateObject();
        if (!g_identity) {
            set_error(client, "Out of memory creating your identity.");
            return NULL;
        }
        cJSON_AddStringToObject(g_identity, "peerId", peer_id);
        cJSON_AddNumberToObject(g_identity, "userId",
                                random_range(100000000, 999999999));
        cJSON_AddStringToObject(g_identity, "presence", "online");
        cJSON_AddBoolToObject(g_identity, "notificationsEnabled", true);
    }
    jset_str(g_identity, "displayName", name);
    jset_str(g_identity, "username", username);
    jset_str(g_identity, "about", about);
    jset_str(g_identity, "accentColor", accent);
    sync_self_from_identity();
    ensure_friend_token();
    ensure_store_shape();
    save_identity();
    save_store();
    copy_text(client->base_url, sizeof(client->base_url), "p2p://local");
    snprintf(client->token, sizeof(client->token), "p2p:%s", g_self_peer_id);
    client->ready = true;
    client->error[0] = '\0';
    g_last_announce = 0;

    cJSON *response = cJSON_CreateObject();
    if (!response)
        return NULL;
    cJSON_AddStringToObject(response, "token", client->token);
    cJSON *user = identity_response();
    if (user)
        cJSON_AddItemToObject(response, "user", user);
    return response;
}

static bool lookup_known_peer_by_user(int user_id, char *peer_id,
                                      size_t peer_id_size, char *name,
                                      size_t name_size, char *username,
                                      size_t username_size)
{
    P2PPeer *peer = peer_find_by_user_id(user_id);
    if (peer) {
        copy_text(peer_id, peer_id_size, peer->peer_id);
        copy_text(name, name_size, peer->display_name);
        copy_text(username, username_size, peer->username);
        return true;
    }
    cJSON *known = ensure_array(g_store, "knownPeers");
    cJSON *item = NULL;
    cJSON_ArrayForEach(item, known) {
        if (json_int(item, "userId", 0) != user_id)
            continue;
        copy_text(peer_id, peer_id_size, jstr(item, "peerId", ""));
        copy_text(name, name_size, jstr(item, "displayName", "User"));
        copy_text(username, username_size, jstr(item, "username", ""));
        return peer_id[0] != '\0';
    }
    return false;
}

static cJSON *dm_summary_with_presence(cJSON *dm)
{
    if (!dm)
        return NULL;
    P2PPeer *peer = peer_find_by_id(jstr(dm, "peerPeerId", ""));
    if (!peer)
        peer = peer_find_by_user_id(json_int(dm, "peerUserId", 0));
    const char *presence = peer_is_online(peer)
                               ? (peer->presence[0] ? peer->presence : "online")
                               : "offline";
    jset_str(dm, "peerPresence", presence);
    return channel_summary(dm, true);
}

static cJSON *api_guilds_get(void)
{
    cJSON *root = cJSON_CreateObject();
    if (!root)
        return NULL;
    cJSON *guilds = cJSON_CreateArray();
    cJSON *guild = NULL;
    cJSON *stored = ensure_array(g_store, "guilds");
    cJSON_ArrayForEach(guild, stored) {
        cJSON *payload = guild_payload(guild);
        if (payload)
            cJSON_AddItemToArray(guilds, payload);
    }
    cJSON_AddItemToObject(root, "guilds", guilds);
    return root;
}

#define P2P_CHANNELS_TOTAL 64 /* the UI loads at most CHANNEL_LIMIT */

static cJSON *api_channel_create(P2PClient *client, int guild_id,
                                 const cJSON *body)
{
    cJSON *guild = guild_find(guild_id);
    if (!guild) {
        set_error(client, "Server not found.");
        return NULL;
    }
    if (!jbool(guild, "owner", false)) {
        set_error(client, "Only the server owner can add channels.");
        return NULL;
    }
    char name[64];
    trim_copy(name, sizeof(name), jstr(body, "name", ""));
    if (strlen(name) < 2) {
        set_error(client, "Channel names need at least 2 characters.");
        return NULL;
    }
    bool is_voice = strcmp(jstr(body, "kind", "text"), "voice") == 0;
    cJSON *channels = ensure_array(guild, "channels");
    cJSON *item = NULL;
    cJSON_ArrayForEach(item, channels)
        if (!strcasecmp(jstr(item, "name", ""), name) &&
            (strcmp(jstr(item, "kind", "text"), "voice") == 0) == is_voice) {
            set_error(client, "This server already has that channel.");
            return NULL;
        }
    int total = cJSON_GetArraySize(ensure_array(g_store, "dms"));
    cJSON_ArrayForEach(item, ensure_array(g_store, "guilds"))
        total += cJSON_GetArraySize(
            cJSON_GetObjectItemCaseSensitive(item, "channels"));
    if (total >= P2P_CHANNELS_TOTAL) {
        set_error(client, "You have reached the channel limit.");
        return NULL;
    }
    cJSON *channel = cJSON_CreateObject();
    if (!channel) {
        set_error(client, "Out of memory creating the channel.");
        return NULL;
    }
    int id = server_new_id();
    cJSON_AddNumberToObject(channel, "id", id);
    cJSON_AddNumberToObject(channel, "guildId", guild_id);
    cJSON_AddStringToObject(channel, "name", name);
    cJSON_AddStringToObject(channel, "topic", "");
    cJSON_AddStringToObject(channel, "kind", is_voice ? "voice" : "text");
    cJSON_AddStringToObject(channel, "category",
                            is_voice ? "Voice Channels" : "Text Channels");
    cJSON_AddNumberToObject(channel, "position", cJSON_GetArraySize(channels));
    cJSON_AddNumberToObject(channel, "lastReadMessageId", 0);
    cJSON_AddArrayToObject(channel, "messages");
    cJSON_AddItemToArray(channels, channel);
    save_store();

    cJSON *sync = cJSON_CreateObject();
    cJSON *payload = sync ? guild_payload(guild) : NULL;
    if (payload) {
        cJSON_AddStringToObject(sync, "type", "guild_sync");
        cJSON_AddItemToObject(sync, "guild", payload);
        broadcast_json(sync, NULL); /* only reaches members of this server */
    }
    cJSON_Delete(sync);

    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "id", id);
    return out;
}

static cJSON *api_guild_create(P2PClient *client, const cJSON *body)
{
    char name[100];
    trim_copy(name, sizeof(name), jstr(body, "name", ""));
    size_t name_len = strlen(name);
    if (name_len < 2 || name_len > 99) {
        set_error(client, "Server name must be between 2 and 100 characters.");
        return NULL;
    }
    if (guild_find_by_name(name)) {
        set_error(client, "A server with this name already exists.");
        return NULL;
    }
    cJSON *guild = cJSON_CreateObject();
    if (!guild) {
        set_error(client, "Out of memory creating the server.");
        return NULL;
    }
    int guild_id = server_new_id();
    cJSON_AddNumberToObject(guild, "id", guild_id);
    cJSON_AddArrayToObject(guild, "hosts");
    unsigned char key[16];
    if (random_bytes(key, sizeof(key))) {
        char hex[33];
        for (int i = 0; i < 16; ++i)
            snprintf(hex + i * 2, 3, "%02x", key[i]);
        cJSON_AddStringToObject(guild, "secret", hex);
    }
    cJSON_AddStringToObject(guild, "name", name);
    char description[240];
    trim_copy(description, sizeof(description),
              jstr(body, "description", "A new server for your community."));
    cJSON_AddStringToObject(guild, "description",
                            description[0] ? description
                                           : "A new server for your community.");
    cJSON_AddStringToObject(guild, "iconColor",
                            jstr(body, "iconColor", "#FFB68C"));
    cJSON_AddNumberToObject(guild, "permissions", 31);
    cJSON_AddBoolToObject(guild, "discoverable",
                          jbool(body, "discoverable", true));
    cJSON_AddBoolToObject(guild, "owner", true);
    cJSON *channels = cJSON_AddArrayToObject(guild, "channels");

    cJSON *general = cJSON_CreateObject();
    if (general) {
        cJSON_AddNumberToObject(general, "id", server_new_id());
        cJSON_AddNumberToObject(general, "guildId", guild_id);
        cJSON_AddStringToObject(general, "name", "general");
        cJSON_AddStringToObject(general, "topic",
                                "A new channel for your community");
        cJSON_AddStringToObject(general, "kind", "text");
        cJSON_AddStringToObject(general, "category", "Text Channels");
        cJSON_AddNumberToObject(general, "position", 0);
        cJSON_AddNumberToObject(general, "lastReadMessageId", 0);
        cJSON_AddArrayToObject(general, "messages");
        cJSON_AddItemToArray(channels, general);
    }
    cJSON *voice = cJSON_CreateObject();
    if (voice) {
        cJSON_AddNumberToObject(voice, "id", server_new_id());
        cJSON_AddNumberToObject(voice, "guildId", guild_id);
        cJSON_AddStringToObject(voice, "name", "Voice");
        cJSON_AddStringToObject(voice, "topic", "Peer-to-peer voice and video");
        cJSON_AddStringToObject(voice, "kind", "voice");
        cJSON_AddStringToObject(voice, "category", "Voice Channels");
        cJSON_AddNumberToObject(voice, "position", 1);
        cJSON_AddNumberToObject(voice, "lastReadMessageId", 0);
        cJSON_AddArrayToObject(voice, "messages");
        cJSON_AddItemToArray(channels, voice);
    }
    cJSON *guilds = ensure_array(g_store, "guilds");
    cJSON_AddItemToArray(guilds, guild);
    save_store();

    cJSON *payload = guild_payload(guild);
    if (payload) {
        cJSON *sync = cJSON_CreateObject();
        if (sync) {
            cJSON_AddStringToObject(sync, "type", "guild_sync");
            cJSON_AddItemToObject(sync, "guild",
                                  cJSON_Duplicate(payload, true));
            broadcast_json(sync, NULL);
            cJSON_Delete(sync);
        }
    }
    return payload;
}

static cJSON *api_guild_members(int guild_id)
{
    cJSON *guild = guild_find(guild_id);
    if (!guild)
        return NULL;
    cJSON *root = cJSON_CreateObject();
    cJSON *members = cJSON_CreateArray();
    cJSON *self_entry = cJSON_CreateObject();
    cJSON_AddItemToObject(self_entry, "user", user_public_self());
    cJSON_AddBoolToObject(self_entry, "owner", jbool(guild, "owner", true));
    cJSON_AddItemToArray(members, self_entry);
    for (int i = 0; i < P2P_MAX_PEERS; ++i) {
        P2PPeer *peer = &g_peers[i];
        if (!peer_is_online(peer) || peer->user_id < 1)
            continue;
        bool member = false;
        for (int c = 0; c < P2P_MAX_CONNS; ++c)
            member = member || (g_conns[c].used &&
                                conn_granted(&g_conns[c], guild_id) &&
                                strcmp(g_conns[c].peer_id, peer->peer_id) == 0);
        if (!member)
            continue;
        cJSON *entry = cJSON_CreateObject();
        cJSON *user = cJSON_CreateObject();
        cJSON_AddNumberToObject(user, "id", peer->user_id);
        cJSON_AddStringToObject(user, "displayName", peer->display_name);
        cJSON_AddStringToObject(user, "username", peer->username);
        cJSON_AddStringToObject(user, "presence",
                                peer->presence[0] ? peer->presence : "online");
        cJSON_AddStringToObject(user, "customStatus", "");
        cJSON_AddItemToObject(entry, "user", user);
        cJSON_AddBoolToObject(entry, "owner", false);
        cJSON_AddItemToArray(members, entry);
    }
    cJSON_AddItemToObject(root, "members", members);
    return root;
}

static cJSON *api_dms_get(void)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *channels = cJSON_CreateArray();
    cJSON *dm = NULL;
    cJSON *dms = ensure_array(g_store, "dms");
    cJSON_ArrayForEach(dm, dms) {
        if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(dm, "hidden")))
            continue;
        if (blocked_user_id(json_int(dm, "peerUserId", 0)))
            continue;
        cJSON *summary = dm_summary_with_presence(dm);
        if (summary)
            cJSON_AddItemToArray(channels, summary);
    }
    cJSON_AddItemToObject(root, "channels", channels);
    return root;
}

static cJSON *api_dm_create(P2PClient *client, const cJSON *body)
{
    int recipient_id = json_int(body, "recipientId", 0);
    if (recipient_id < 1) {
        set_error(client, "Choose a person to message.");
        return NULL;
    }
    if (recipient_id == g_self_user_id) {
        set_error(client, "You cannot start a direct message with yourself.");
        return NULL;
    }
    if (blocked_user_id(recipient_id)) {
        set_error(client, "You have blocked this user. Unblock them first.");
        return NULL;
    }
    char peer_id[64], name[64], username[64];
    if (!lookup_known_peer_by_user(recipient_id, peer_id, sizeof(peer_id),
                                   name, sizeof(name), username,
                                   sizeof(username))) {
        set_error(client,
                  "That person has not connected yet. Try again in a minute.");
        return NULL;
    }
    cJSON *dm = dm_ensure(peer_id, recipient_id, name, username);
    if (!dm) {
        set_error(client, "Could not create the direct message.");
        return NULL;
    }
    dm_set_hidden(recipient_id, false);
    save_store();
    cJSON *open = cJSON_CreateObject();
    if (open) {
        cJSON_AddStringToObject(open, "type", "dm_open");
        cJSON_AddItemToObject(open, "dm", dm_meta_payload(dm));
        send_json_to_peer(peer_id, open);
        cJSON_Delete(open);
    }
    g_event_flags |= P2P_EVENT_CHANNELS;
    return dm_summary_with_presence(dm);
}

static bool contains_nocase(const char *text, const char *query)
{
    size_t len = strlen(query);
    for (; *text; ++text)
        if (strncasecmp(text, query, len) == 0)
            return true;
    return false;
}

static bool message_matches(const cJSON *msg, const char *query)
{
    if (blocked_user_id(json_int(msg, "senderId", 0)))
        return false;
    if (!query[0])
        return true;
    const cJSON *author = cJSON_GetObjectItemCaseSensitive(msg, "author");
    if (contains_nocase(jstr(msg, "content", ""), query) ||
        contains_nocase(jstr(author, "displayName", ""), query))
        return true;
    const cJSON *file = NULL;
    cJSON_ArrayForEach(file, cJSON_GetObjectItemCaseSensitive(msg, "attachments"))
        if (contains_nocase(jstr(file, "filename", ""), query))
            return true;
    return false;
}


static cJSON *api_channel_messages_get(int channel_id, int limit,
                                       const cJSON *body)
{
    cJSON *channel = channel_find_any(channel_id, NULL, NULL);
    if (!channel)
        return NULL;
    if (limit < 1)
        limit = 50;
    if (limit > 200)
        limit = 200;
    cJSON *messages = channel_messages(channel);
    int total = cJSON_GetArraySize(messages);
    cJSON **top = total > 0 ? calloc((size_t)total, sizeof(*top)) : NULL;
    int top_count = 0;
    const char *search = jstr(body, "search", "");
    const cJSON *until = cJSON_GetObjectItemCaseSensitive(body, "until");
    int end = 0;
    if (top) {
        cJSON *msg = NULL;
        cJSON_ArrayForEach(msg, messages) {
            if (message_matches(msg, search)) {
                top[top_count++] = msg;

                if (until && compare_message_order(msg, until) <= 0)
                    end = top_count;
            }
        }
    }
    if (!until)
        end = top_count;
    end += json_int_signed(body, "shift");
    int full = top_count < limit ? top_count : limit;
    if (end < full)
        end = full;
    if (end > top_count)
        end = top_count;
    int start = end > limit ? end - limit : 0;
    cJSON *root = cJSON_CreateObject();
    cJSON *out = cJSON_CreateArray();
    for (int i = start; i < end; ++i) {
        cJSON *view = message_duplicate_for_view(channel, top[i]);
        if (view)
            cJSON_AddItemToArray(out, view);
    }
    free(top);
    cJSON_AddItemToObject(root, "messages", out);
    cJSON_AddBoolToObject(root, "hasOlder", start > 0);
    cJSON_AddBoolToObject(root, "hasNewer", end < top_count);
    return root;
}

static cJSON *api_channel_message_create(P2PClient *client, int channel_id,
                                         const cJSON *body)
{
    bool is_dm = false;
    cJSON *owner = NULL;
    cJSON *channel = channel_find_any(channel_id, &is_dm, &owner);
    if (!channel) {
        set_error(client, "Channel not found.");
        return NULL;
    }
    if (is_dm && owner &&
        blocked_user_id(json_int(owner, "peerUserId", 0))) {
        set_error(client, "You have blocked this user. Unblock them first.");
        return NULL;
    }
    const char *content = jstr(body, "content", "");
    const cJSON *attachment_ids =
        cJSON_GetObjectItemCaseSensitive(body, "attachmentIds");
    int attachment_count =
        cJSON_IsArray(attachment_ids) ? cJSON_GetArraySize(attachment_ids) : 0;
    if ((!content || !content[0]) && attachment_count == 0) {
        set_error(client, "Write a message before sending.");
        return NULL;
    }
    int reply_to_id = json_int(body, "replyToId", 0);
    if (reply_to_id > 0) {
        cJSON *root_msg =
            message_find_in_array(channel_messages(channel), reply_to_id, NULL);
        if (!root_msg) {
            set_error(client, "The message you are replying to no longer exists.");
            return NULL;
        }
    }
    cJSON *msg = build_self_message(content, attachment_ids, channel,
                                    reply_to_id);
    if (msg && jstr(body, "voice", "")[0]) {
        cJSON_AddStringToObject(msg, "voice", jstr(body, "voice", ""));
        cJSON_AddNumberToObject(msg, "voiceMs", json_int(body, "voiceMs", 0));
    }
    if (!msg) {
        set_error(client, "Could not create the message.");
        return NULL;
    }
    if (!message_insert(channel, msg)) {
        set_error(client, "Could not save the message.");
        return NULL;
    }
    save_store();
    cJSON *view = message_duplicate_for_view(channel, msg);
    cJSON *env = make_channel_envelope(channel, is_dm, owner, "chat_message");
    if (env && view) {
        cJSON_AddItemToObject(env, "message", cJSON_Duplicate(view, true));
        broadcast_channel_envelope(channel, is_dm, owner, env);
    }
    cJSON_Delete(env);
    return view;
}

static cJSON *api_message_update(P2PClient *client, int message_id,
                                 const cJSON *body, bool pin_toggle,
                                 bool pin_value)
{
    cJSON *channel = NULL;
    bool is_dm = false;
    cJSON *msg = message_find_any(message_id, &channel, &is_dm, NULL);
    if (!msg || !channel) {
        set_error(client, "Message not found.");
        return NULL;
    }
    if (json_int(msg, "senderId", 0) != g_self_user_id) {
        set_error(client, "You can only change your own messages.");
        return NULL;
    }
    int channel_id = json_int(channel, "id", 0);
    cJSON *owner = NULL;
    bool dummy_dm = false;
    channel = channel_find_any(channel_id, &dummy_dm, &owner);
    if (!channel) {
        set_error(client, "Channel not found.");
        return NULL;
    }
    is_dm = dummy_dm;
    if (pin_toggle) {
        jset_bool(msg, "pinned", pin_value);
    } else {
        const char *content = jstr(body, "content", "");
        if (!content || !content[0]) {
            set_error(client, "Message cannot be empty.");
            return NULL;
        }
        jset_str(msg, "content", content);
        char edited[32];
        now_iso(edited, sizeof(edited));
        jset_str(msg, "editedAt", edited);
    }
    save_store();
    cJSON *view = message_duplicate_for_view(channel, msg);
    cJSON *env = make_channel_envelope(channel, is_dm, owner, "chat_update");
    if (env && view) {
        cJSON_AddItemToObject(env, "message", cJSON_Duplicate(view, true));
        broadcast_channel_envelope(channel, is_dm, owner, env);
    }
    cJSON_Delete(env);
    return view;
}

static cJSON *api_message_delete(P2PClient *client, int message_id)
{
    cJSON *channel = NULL;
    bool is_dm = false;
    cJSON *msg = message_find_any(message_id, &channel, &is_dm, NULL);
    if (!msg || !channel) {
        set_error(client, "Message not found.");
        return NULL;
    }
    if (json_int(msg, "senderId", 0) != g_self_user_id) {
        set_error(client, "You can only delete your own messages.");
        return NULL;
    }
    int channel_id = json_int(channel, "id", 0);
    cJSON *owner = NULL;
    bool dummy_dm = false;
    channel = channel_find_any(channel_id, &dummy_dm, &owner);
    if (!channel)
        channel = channel_find_any(channel_id, &is_dm, NULL);
    is_dm = dummy_dm;
    message_delete_record(channel, message_id, g_self_user_id);
    save_store();
    cJSON *env = make_channel_envelope(channel, is_dm, owner, "chat_delete");
    if (env) {
        cJSON_AddNumberToObject(env, "messageId", message_id);
        broadcast_channel_envelope(channel, is_dm, owner, env);
    }
    cJSON_Delete(env);
    cJSON *result = cJSON_CreateObject();
    return result;
}

static cJSON *api_channel_mark_read(P2PClient *client, int channel_id)
{
    bool is_dm = false;
    cJSON *channel = channel_find_any(channel_id, &is_dm, NULL);
    if (!channel) {
        set_error(client, "Channel not found.");
        return NULL;
    }
    cJSON *messages = channel_messages(channel);
    int max_id = 0;
    int max_peer_id = 0;
    const char *latest_at = "";
    cJSON *msg = NULL;
    cJSON_ArrayForEach(msg, messages) {
        int id = json_int(msg, "id", 0);
        if (id > max_id)
            max_id = id;
        if (json_int(msg, "senderId", 0) != g_self_user_id && id > max_peer_id)
            max_peer_id = id;
        const char *created = jstr(msg, "createdAt", "");
        if (created[0] && strcmp(created, latest_at) > 0)
            latest_at = created;
    }
    bool changed = false;
    if (latest_at[0] && strcmp(jstr(channel, "lastReadAt", ""), latest_at) < 0) {
        jset_str(channel, "lastReadAt", latest_at);
        changed = true;
    }
    if (max_id > json_int(channel, "lastReadMessageId", 0)) {
        jset_int(channel, "lastReadMessageId", max_id);
        changed = true;
    }
    if (changed)
        save_store();
    if (is_dm) {
        cJSON *receipt = cJSON_CreateObject();
        if (receipt) {
            cJSON_AddStringToObject(receipt, "type", "read_receipt");
            cJSON_AddNumberToObject(receipt, "channelId", channel_id);
            cJSON_AddNumberToObject(receipt, "userId", g_self_user_id);
            cJSON_AddNumberToObject(receipt, "lastReadMessageId", max_peer_id);
            const char *peer_id = jstr(channel, "peerPeerId", "");
            if (peer_id[0] && max_peer_id > 0)
                send_json_to_peer(peer_id, receipt);
            cJSON_Delete(receipt);
        }
    }
    return cJSON_CreateObject();
}

static cJSON *api_channel_typing(int channel_id)
{
    cJSON *channel = channel_find_any(channel_id, NULL, NULL);
    if (!channel)
        return cJSON_CreateObject();
    cJSON *msg = cJSON_CreateObject();
    if (msg) {
        cJSON_AddStringToObject(msg, "type", "typing");
        cJSON_AddNumberToObject(msg, "channelId", channel_id);
        cJSON_AddNumberToObject(msg, "userId", g_self_user_id);
        cJSON_AddStringToObject(msg, "displayName", g_self_display_name);
        broadcast_json(msg, NULL);
        cJSON_Delete(msg);
    }
    return cJSON_CreateObject();
}

static cJSON *api_channel_invite(P2PClient *client, int channel_id,
                                 const cJSON *body)
{
    cJSON *channel = channel_find_any(channel_id, NULL, NULL);
    if (!channel) {
        set_error(client, "Channel not found.");
        return NULL;
    }
    const char *email = jstr(body, "email", "");
    if (email && email[0]) {
        set_error(client,
                  "Email delivery is unavailable in peer-to-peer mode. Share the invite link instead.");
        return NULL;
    }
    if (!g_network_ready)
        network_init();
    bool is_dm = false;
    cJSON *guild = NULL;
    channel_find_any(channel_id, &is_dm, &guild);
    char host[80];
    get_advertised_host(host, sizeof(host));
    if (is_dm || !guild || !host[0]) {
        set_error(client, is_dm || !guild ? "Only servers can have invites."
                                          : "Wait for Tor to connect, then retry.");
        return NULL;
    }
    if (!jstr(guild, "secret", "")[0]) {
        unsigned char key[16];
        char hex[33];
        if (!random_bytes(key, sizeof(key))) {
            set_error(client, "Could not create an invite.");
            return NULL;
        }
        for (int i = 0; i < 16; ++i)
            snprintf(hex + i * 2, 3, "%02x", key[i]);
        jset_str(guild, "secret", hex);
        save_store();
    }
    char url[256];
    snprintf(url, sizeof(url), "aroma://server/%s/%d/%s", host,
             json_int(guild, "id", 0), jstr(guild, "secret", ""));
    cJSON *out = cJSON_CreateObject();
    cJSON_AddStringToObject(out, "url", url);
    return out;
}

static cJSON *ice_servers(void)
{
    cJSON *list = cJSON_CreateArray();
    cJSON *stun = cJSON_CreateObject();
    cJSON_AddStringToObject(stun, "urls", "stun:stun.l.google.com:19302");
    cJSON_AddItemToArray(list, stun);
    const char *url = getenv("AROMA_TURN_URL");
    if (url && url[0]) {
        const char *user = getenv("AROMA_TURN_USER");
        const char *pass = getenv("AROMA_TURN_PASS");
        cJSON *turn = cJSON_CreateObject();
        cJSON_AddStringToObject(turn, "urls", url);
        cJSON_AddStringToObject(turn, "username", user ? user : "");
        cJSON_AddStringToObject(turn, "credential", pass ? pass : "");
        cJSON_AddItemToArray(list, turn);
    }
    return list;
}


static void ring_end(void)
{
    if (!g_ring_channel || g_self_voice_channel == g_ring_channel)
        return;
    cJSON *dm = dm_find(g_ring_channel);
    bool missed = dm && !g_ring_answered;
    g_ring_channel = 0;
    cJSON *msg = missed ? build_self_message("Missed call", NULL, dm, 0) : NULL;
    if (!msg)
        return;
    cJSON_AddTrueToObject(msg, "missedCall");
    if (!message_insert(dm, msg))
        return;
    save_store();
    g_event_flags |= P2P_EVENT_MESSAGES | P2P_EVENT_CHANNELS;
    cJSON *view = message_duplicate_for_view(dm, msg);
    cJSON *env = make_channel_envelope(dm, true, NULL, "chat_message");
    if (env && view) {
        cJSON_AddItemToObject(env, "message", view);
        view = NULL;
        broadcast_channel_envelope(dm, true, NULL, env);
    }
    cJSON_Delete(view);
    cJSON_Delete(env);
}

static void ring_start(int channel_id)
{
    cJSON *dm = dm_find(channel_id);
    int user_id = dm ? json_int(dm, "peerUserId", 0) : 0;
    if (!is_friend(user_id))
        return;
    P2PPeer *peer = peer_find_by_user_id(user_id);
    g_ring_channel = channel_id;

    g_ring_answered = peer && peer->voice_channel_id == channel_id;
}

static cJSON *api_voice_join(int channel_id)
{
    cJSON *channel = channel_find_any(channel_id, NULL, NULL);
    if (!channel)
        return NULL;
    bool joining = g_self_voice_channel != channel_id;
    if (joining) {
        char session[48];
        random_hex(session, sizeof(session), 12);
        g_self_voice_channel = channel_id;
        copy_text(g_self_voice_session, sizeof(g_self_voice_session), session);
    }
    g_self_voice_mute = false;
    g_self_voice_deaf = false;
    g_self_voice_video = false;
    free(g_voice_participants_cache);
    g_voice_participants_cache = NULL;
    broadcast_voice_presence();
    g_last_announce = 0;
    if (joining) {
        ring_end();
        ring_start(channel_id);
        invite_friends_to_call(channel_id);
    }
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "sessionId", g_self_voice_session);
    cJSON_AddNumberToObject(root, "latestSignalId", 0);
    cJSON *participants = voice_participants_array(channel_id);
    cJSON_AddItemToObject(root, "participants",
                          participants ? participants : cJSON_CreateArray());
    cJSON_AddItemToObject(root, "iceServers", ice_servers());
    return root;
}

static cJSON *api_voice_leave(int channel_id)
{
    if (channel_id <= 0 || g_self_voice_channel == channel_id)
        g_self_voice_channel = 0;
    if (g_self_voice_channel == 0) {
        g_self_voice_session[0] = '\0';
        g_self_voice_mute = false;
        g_self_voice_deaf = false;
        g_self_voice_video = false;
        free(g_voice_participants_cache);
        g_voice_participants_cache = NULL;
        broadcast_voice_presence();
        g_last_announce = 0;
        ring_end();
    }
    return cJSON_CreateObject();
}

static cJSON *api_voice_state_update(const cJSON *body)
{
    g_self_voice_mute = jbool(body, "selfMute", g_self_voice_mute);
    g_self_voice_deaf = jbool(body, "selfDeaf", g_self_voice_deaf);
    g_self_voice_video = jbool(body, "video", g_self_voice_video);
    broadcast_voice_presence();
    g_last_announce = 0;
    return cJSON_CreateObject();
}


static cJSON *friend_requests_payload(cJSON *array)
{
    cJSON *out = cJSON_CreateArray();
    if (!out)
        return NULL;
    cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, array) {
        cJSON *wrap = cJSON_CreateObject();
        if (!wrap)
            continue;
        cJSON_AddNumberToObject(wrap, "id", json_int(entry, "id", 0));
        cJSON_AddStringToObject(wrap, "createdAt",
                                jstr(entry, "createdAt", ""));
        cJSON *stored_user =
            cJSON_GetObjectItemCaseSensitive(entry, "user");
        if (blocked_user_id(json_int(stored_user, "id", 0))) {
            cJSON_Delete(wrap);
            continue;
        }
        cJSON *copy = friend_user_copy(stored_user);
        if (copy)
            cJSON_AddItemToObject(wrap, "user", copy);
        cJSON_AddItemToArray(out, wrap);
    }
    return out;
}

static cJSON *api_friends_get(void)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *friends_out = cJSON_CreateArray();
    cJSON *friends = ensure_array(g_store, "friends");
    cJSON *friend_entry = NULL;
    cJSON_ArrayForEach(friend_entry, friends) {
        if (blocked_user_id(json_int(friend_entry, "id", 0)))
            continue;
        cJSON *copy = friend_user_copy(friend_entry);
        if (copy)
            cJSON_AddItemToArray(friends_out, copy);
    }
    cJSON_AddItemToObject(root, "friends", friends_out);
    cJSON_AddItemToObject(root, "incoming",
                          friend_requests_payload(ensure_array(g_store, "incoming")));
    cJSON_AddItemToObject(root, "outgoing",
                          friend_requests_payload(ensure_array(g_store, "outgoing")));
    return root;
}

static cJSON *api_peer_connect(P2PClient *client, const cJSON *body)
{
    char host[128] = "";
    int port = json_int(body, "port", 0);
    copy_text(host, sizeof(host), jstr(body, "host", ""));
    if (!host[0] || port <= 0) {
        char addr[256];
        copy_text(addr, sizeof(addr), jstr(body, "address", ""));
        const char *colon = strrchr(addr, ':');
        if (colon && colon != addr) {
            size_t hlen = (size_t)(colon - addr);
            if (hlen >= sizeof(host))
                hlen = sizeof(host) - 1;
            memcpy(host, addr, hlen);
            host[hlen] = '\0';
            port = atoi(colon + 1);
        } else if (!host[0]) {
            copy_text(host, sizeof(host), addr);
        }
    }
    if (port <= 0)
        port = P2P_TCP_PORT;
    if (!host[0] || !is_valid_host_token(host) || port <= 0 || port > 65535) {
        set_error(client, "Enter a reachable peer host/address.");
        return NULL;
    }
    if (!g_network_ready)
        network_init();
    P2PConn *conn = conn_start_outgoing_address(host, port);
    if (!conn) {
        set_error(client, "Could not start a connection to that peer address.");
        return NULL;
    }
    cJSON *out = cJSON_CreateObject();
    if (!out)
        return NULL;
    cJSON_AddBoolToObject(out, "ok", true);
    cJSON_AddStringToObject(out, "host", host);
    cJSON_AddNumberToObject(out, "port", port);
    cJSON_AddStringToObject(out, "status", "connecting");
    return out;
}

static cJSON *api_friend_qr_get(P2PClient *client)
{
    char payload[512];
    if (!build_friend_qr_payload(payload, sizeof(payload))) {
        set_error(client, "Could not create a friend QR code.");
        return NULL;
    }
    char host[64] = "";
    int port = g_tcp_port > 0 ? g_tcp_port : P2P_TCP_PORT;
    const char *public_port = getenv("AROMA_P2P_PUBLIC_PORT");
    if (public_port && public_port[0]) {
        int p = atoi(public_port);
        if (p > 0 && p < 65536)
            port = p;
    }
    get_advertised_host(host, sizeof(host));
    if (!is_valid_host_token(host) || strcmp(host, "0.0.0.0") == 0 ||
        strcmp(host, "127.0.0.1") == 0)
        host[0] = '\0';
    cJSON *out = cJSON_CreateObject();
    if (!out)
        return NULL;
    cJSON_AddStringToObject(out, "payload", payload);
    cJSON_AddStringToObject(out, "peerId", g_self_peer_id);
    cJSON_AddNumberToObject(out, "userId", g_self_user_id);
    cJSON_AddStringToObject(out, "displayName", g_self_display_name);
    cJSON_AddStringToObject(out, "username", g_self_username);
    cJSON_AddStringToObject(out, "about", g_self_about);
    cJSON_AddStringToObject(out, "accentColor", g_self_accent_color);
    cJSON_AddStringToObject(out, "host", host);
    cJSON_AddNumberToObject(out, "port", host[0] ? port : 0);
    return out;
}

static cJSON *api_friend_qr_add(P2PClient *client, const cJSON *body)
{
    const char *payload = jstr(body, "payload",
                               jstr(body, "qr", jstr(body, "code", "")));
    if (strncmp(payload, "aroma://server/", 15) == 0)
        return server_join(client, payload);
    FriendQrInfo info;
    if (!parse_friend_qr_payload(payload, &info)) {
        set_error(client, "That QR code is not a valid Aroma friend code.");
        return NULL;
    }
    if (strcmp(info.peer_id, g_self_peer_id) == 0 ||
        info.user_id == g_self_user_id) {
        set_error(client, "You cannot add yourself as a friend.");
        return NULL;
    }
    if (blocked_user_id(info.user_id)) {
        set_error(client, "You have blocked this user. Unblock them first.");
        return NULL;
    }

    uint8_t pub[E2EE_KEY_LEN + 4];
    if (e2ee_base64_decode(info.pub_b64, pub, sizeof(pub)) != E2EE_KEY_LEN) {
        set_error(client, "This code has no security key. Ask for a new one.");
        return NULL;
    }
    cJSON *known_peers = ensure_array(g_store, "knownPeers");
    cJSON *known = NULL;
    cJSON *it = NULL;
    cJSON_ArrayForEach(it, known_peers) {
        bool same_peer = strcmp(jstr(it, "peerId", ""), info.peer_id) == 0;
        const char *pinned = jstr(it, "pinnedPub", "");
        if ((!same_peer && json_int(it, "userId", 0) == info.user_id) ||
            (same_peer && pinned[0] && strcmp(pinned, info.pub_b64) != 0)) {
            set_error(client, "This code conflicts with a contact you already "
                              "know. Do not trust it without checking.");
            return NULL;
        }
        if (same_peer)
            known = it;
    }
    if (!known) {
        known = cJSON_CreateObject();
        if (!known) {
            set_error(client, "Could not prepare the friend QR.");
            return NULL;
        }
        cJSON_AddStringToObject(known, "peerId", info.peer_id);
        cJSON_AddItemToArray(known_peers, known);
    }
    char fp[24];
    e2ee_key_fingerprint(pub, fp, sizeof(fp));
    jset_str(known, "pinnedPub", info.pub_b64);
    jset_str(known, "pinnedFp", fp);
    jset_str(known, "peerId", info.peer_id);
    jset_int(known, "userId", info.user_id);
    if (info.display_name[0])
        jset_str(known, "displayName", info.display_name);
    else if (!jstr(known, "displayName", "")[0])
        jset_str(known, "displayName", "User");
    if (info.username[0])
        jset_str(known, "username", info.username);
    if (info.about[0])
        jset_str(known, "about", info.about);
    if (info.accent_color[0])
        jset_str(known, "accentColor", info.accent_color);
    if (info.host[0] && info.port > 0) {
        jset_str(known, "host", info.host);
        jset_int(known, "port", info.port);
    }

    P2PPeer *live = peer_find_by_id(info.peer_id);
    if (!live) {
        P2PPeer *by_user = peer_find_by_user_id(info.user_id);
        if (by_user && strcmp(by_user->peer_id, info.peer_id) == 0)
            live = by_user;
    }
    if (!live)
        live = peer_find_or_add(info.peer_id);
    if (live) {
        live->user_id = info.user_id;
        if (info.display_name[0])
            copy_text(live->display_name, sizeof(live->display_name),
                      info.display_name);
        else if (!live->display_name[0])
            copy_text(live->display_name, sizeof(live->display_name), "User");
        if (info.username[0])
            copy_text(live->username, sizeof(live->username), info.username);
        if (!live->presence[0])
            copy_text(live->presence, sizeof(live->presence), "online");
        if (info.host[0] && info.port > 0) {
            copy_text(live->ip, sizeof(live->ip), info.host);
            live->port = info.port;
            live->last_seen = time(NULL);
            live->direct_hint = true;
        }
    }

    cJSON *friends = ensure_array(g_store, "friends");
    cJSON *existing_friend = friend_entry_find(friends, info.user_id);
    if (existing_friend) {
        save_store();
        cJSON *out = cJSON_CreateObject();
        if (!out)
            return NULL;
        cJSON_AddStringToObject(out, "status", "already_friends");
        cJSON *public_user = friend_user_copy(existing_friend);
        if (public_user)
            cJSON_AddItemToObject(out, "user", public_user);
        return out;
    }

    cJSON *user = cJSON_CreateObject();
    if (!user) {
        set_error(client, "Could not prepare the friend QR.");
        return NULL;
    }
    cJSON_AddNumberToObject(user, "id", info.user_id);
    cJSON_AddStringToObject(user, "displayName",
                            info.display_name[0] ? info.display_name : "User");
    cJSON_AddStringToObject(user, "username", info.username);
    cJSON_AddStringToObject(user, "presence", "online");
    cJSON_AddStringToObject(user, "peerId", info.peer_id);

    cJSON *incoming = ensure_array(g_store, "incoming");
    cJSON *incoming_entry = request_find_user(incoming, info.user_id);
    if (incoming_entry) {
        int request_id = json_int(incoming_entry, "remoteId",
                                  json_int(incoming_entry, "id", 0));
        array_remove_pointer(incoming, incoming_entry);
        friend_add_from_user(user);
        save_store();
        cJSON *accept = cJSON_CreateObject();
        if (accept) {
            cJSON_AddStringToObject(accept, "type", "friend_accept");
            cJSON_AddNumberToObject(accept, "requestId", request_id);
            cJSON *self_user = self_friend_user();
            if (self_user)
                cJSON_AddItemToObject(accept, "user", self_user);
            send_json_to_peer(info.peer_id, accept);
            cJSON_Delete(accept);
        }
        cJSON *out = cJSON_CreateObject();
        if (!out) {
            cJSON_Delete(user);
            return NULL;
        }
        cJSON_AddStringToObject(out, "status", "accepted");
        cJSON_AddItemToObject(out, "user", user);
        if (live)
            maybe_connect_peer(live);
        g_event_flags |= P2P_EVENT_FRIENDS;
        return out;
    }

    cJSON *outgoing = ensure_array(g_store, "outgoing");
    cJSON *outgoing_entry = request_find_user(outgoing, info.user_id);
    if (outgoing_entry) {
        cJSON_DeleteItemFromObjectCaseSensitive(outgoing_entry, "user");
        cJSON_AddItemToObject(outgoing_entry, "user", cJSON_Duplicate(user, true));
        if (info.token[0])
            jset_str(outgoing_entry, "inviteToken", info.token);
        else
            cJSON_DeleteItemFromObjectCaseSensitive(outgoing_entry, "inviteToken");
        save_store();
        send_friend_request_message(info.peer_id,
                                    json_int(outgoing_entry, "id", 0),
                                    jstr(outgoing_entry, "createdAt", ""),
                                    info.token);
        if (live)
            maybe_connect_peer(live);
        g_event_flags |= P2P_EVENT_FRIENDS;
        cJSON *out = cJSON_CreateObject();
        if (!out) {
            cJSON_Delete(user);
            return NULL;
        }
        cJSON_AddStringToObject(out, "status", "pending");
        cJSON *request = cJSON_CreateObject();
        if (request) {
            cJSON_AddNumberToObject(request, "id",
                                    json_int(outgoing_entry, "id", 0));
            cJSON_AddStringToObject(request, "createdAt",
                                    jstr(outgoing_entry, "createdAt", ""));
            cJSON_AddItemToObject(request, "user", user);
            cJSON_AddItemToObject(out, "request", request);
        } else {
            cJSON_Delete(user);
        }
        return out;
    }

    int request_id = store_next_id();
    char created[32];
    now_iso(created, sizeof(created));
    cJSON *entry = cJSON_CreateObject();
    if (!entry) {
        cJSON_Delete(user);
        set_error(client, "Could not prepare the friend request.");
        return NULL;
    }
    cJSON_AddNumberToObject(entry, "id", request_id);
    cJSON_AddStringToObject(entry, "createdAt", created);
    cJSON_AddItemToObject(entry, "user", cJSON_Duplicate(user, true));
    if (info.token[0])
        cJSON_AddStringToObject(entry, "inviteToken", info.token);
    cJSON_AddItemToArray(outgoing, entry);
    save_store();
    send_friend_request_message(info.peer_id, request_id, created, info.token);
    if (live)
        maybe_connect_peer(live);
    g_event_flags |= P2P_EVENT_FRIENDS;

    cJSON *out = cJSON_CreateObject();
    if (!out) {
        cJSON_Delete(user);
        return NULL;
    }
    cJSON_AddStringToObject(out, "status", "pending");
    cJSON *request = cJSON_CreateObject();
    if (request) {
        cJSON_AddNumberToObject(request, "id", request_id);
        cJSON_AddStringToObject(request, "createdAt", created);
        cJSON_AddItemToObject(request, "user", user);
        cJSON_AddItemToObject(out, "request", request);
    } else {
        cJSON_Delete(user);
    }
    return out;
}

static cJSON *api_friend_request_create(P2PClient *client, const cJSON *body)
{
    const char *typed = jstr(body, "username", "");
    while (*typed == ' ')
        ++typed;
    if (strncmp(typed, "aroma://", 8) == 0) {
        cJSON *code = cJSON_CreateObject();
        cJSON_AddStringToObject(code, "payload", typed);
        cJSON *result = api_friend_qr_add(client, code);
        cJSON_Delete(code);
        return result;
    }
    char username[96];
    trim_copy(username, sizeof(username), jstr(body, "username", ""));
    if (!username[0]) {
        set_error(client, "Enter a username to add.");
        return NULL;
    }
    const char *lookup = username[0] == '@' ? username + 1 : username;
    cJSON *known = known_peer_find_by_username(lookup);
    if (!known) {
        set_error(client,
                  "No connected user has that username. Add them with their friend code.");
        return NULL;
    }
    int target_uid = json_int(known, "userId", 0);
    const char *target_peer_id = jstr(known, "peerId", "");
    if (target_uid < 1 || !target_peer_id[0]) {
        set_error(client, "That user is not available yet.");
        return NULL;
    }
    if (target_uid == g_self_user_id) {
        set_error(client, "You cannot add yourself as a friend.");
        return NULL;
    }
    if (blocked_user_id(target_uid)) {
        set_error(client, "You have blocked this user. Unblock them first.");
        return NULL;
    }
    cJSON *friends = ensure_array(g_store, "friends");
    if (friend_entry_find(friends, target_uid)) {
        set_error(client, "You are already friends.");
        return NULL;
    }
    cJSON *user = known_peer_user_object(known);
    if (!user) {
        set_error(client, "Could not prepare the friend request.");
        return NULL;
    }
    cJSON *incoming = ensure_array(g_store, "incoming");
    cJSON *incoming_entry = request_find_user(incoming, target_uid);
    if (incoming_entry) {
        int request_id = json_int(incoming_entry, "remoteId",
                                  json_int(incoming_entry, "id", 0));
        cJSON *accept_user = cJSON_Duplicate(user, true);
        array_remove_pointer(incoming, incoming_entry);
        friend_add_from_user(accept_user);
        cJSON_Delete(accept_user);
        save_store();
        cJSON *accept = cJSON_CreateObject();
        if (accept) {
            cJSON_AddStringToObject(accept, "type", "friend_accept");
            cJSON_AddNumberToObject(accept, "requestId", request_id);
            cJSON *self_user = self_friend_user();
            if (self_user)
                cJSON_AddItemToObject(accept, "user", self_user);
            send_json_to_peer(target_peer_id, accept);
            cJSON_Delete(accept);
        }
        cJSON_Delete(user);
        cJSON *out = cJSON_CreateObject();
        cJSON_AddStringToObject(out, "status", "accepted");
        return out;
    }
    cJSON *outgoing = ensure_array(g_store, "outgoing");
    if (request_find_user(outgoing, target_uid)) {
        cJSON_Delete(user);
        set_error(client, "Friend request is already pending.");
        return NULL;
    }
    int request_id = store_next_id();
    char created[32];
    now_iso(created, sizeof(created));
    cJSON *entry = cJSON_CreateObject();
    cJSON_AddNumberToObject(entry, "id", request_id);
    cJSON_AddStringToObject(entry, "createdAt", created);
    cJSON_AddItemToObject(entry, "user", cJSON_Duplicate(user, true));
    cJSON_AddItemToArray(outgoing, entry);
    save_store();
    cJSON *msg = cJSON_CreateObject();
    if (msg) {
        cJSON_AddStringToObject(msg, "type", "friend_request");
        cJSON_AddNumberToObject(msg, "requestId", request_id);
        cJSON_AddStringToObject(msg, "createdAt", created);
        cJSON *self_user = self_friend_user();
        if (self_user)
            cJSON_AddItemToObject(msg, "user", self_user);
        send_json_to_peer(target_peer_id, msg);
        cJSON_Delete(msg);
    }
    g_event_flags |= P2P_EVENT_FRIENDS;
    cJSON *out = cJSON_CreateObject();
    cJSON_AddStringToObject(out, "status", "pending");
    cJSON *request = cJSON_CreateObject();
    cJSON_AddNumberToObject(request, "id", request_id);
    cJSON_AddStringToObject(request, "createdAt", created);
    cJSON_AddItemToObject(request, "user", user);
    cJSON_AddItemToObject(out, "request", request);
    return out;
}

static cJSON *api_friend_request_accept(P2PClient *client, int request_id)
{
    cJSON *incoming = ensure_array(g_store, "incoming");
    cJSON *entry = request_find(incoming, request_id);
    if (!entry) {
        set_error(client, "Friend request not found.");
        return NULL;
    }
    cJSON *user = cJSON_GetObjectItemCaseSensitive(entry, "user");
    cJSON *copy = cJSON_IsObject(user) ? cJSON_Duplicate(user, true) : NULL;
    if (!copy) {
        set_error(client, "Friend request is invalid.");
        return NULL;
    }
    const char *peer_id = jstr(copy, "peerId", "");
    int remote_id = json_int(entry, "remoteId", request_id);
    array_remove_pointer(incoming, entry);
    friend_add_from_user(copy);
    save_store();
    if (peer_id[0]) {
        cJSON *accept = cJSON_CreateObject();
        if (accept) {
            cJSON_AddStringToObject(accept, "type", "friend_accept");
            cJSON_AddNumberToObject(accept, "requestId", remote_id);
            cJSON *self_user = self_friend_user();
            if (self_user)
                cJSON_AddItemToObject(accept, "user", self_user);
            send_json_to_peer(peer_id, accept);
            cJSON_Delete(accept);
        }
    }
    cJSON *out = cJSON_CreateObject();
    cJSON_AddStringToObject(out, "status", "accepted");
    cJSON *public_user = friend_user_copy(copy);
    if (public_user)
        cJSON_AddItemToObject(out, "user", public_user);
    cJSON_Delete(copy);
    return out;
}

static cJSON *api_friend_request_delete(P2PClient *client, int request_id)
{
    cJSON *incoming = ensure_array(g_store, "incoming");
    cJSON *entry = request_find(incoming, request_id);
    if (entry) {
        const cJSON *user =
            cJSON_GetObjectItemCaseSensitive(entry, "user");
        char peer_id[64] = "";
        if (cJSON_IsObject(user))
            copy_text(peer_id, sizeof(peer_id), jstr(user, "peerId", ""));
        int remote_id = json_int(entry, "remoteId", request_id);
        cJSON *no = cJSON_CreateObject();
        cJSON_AddNumberToObject(no, "userId", json_int(user, "id", 0));
        cJSON_AddStringToObject(no, "createdAt", jstr(entry, "createdAt", ""));
        cJSON_AddItemToArray(ensure_array(g_store, "declined"), no);
        array_remove_pointer(incoming, entry);
        save_store();
        if (peer_id[0]) {
            cJSON *decline = cJSON_CreateObject();
            if (decline) {
                cJSON_AddStringToObject(decline, "type", "friend_decline");
                cJSON_AddNumberToObject(decline, "requestId", remote_id);
                send_json_to_peer(peer_id, decline);
                cJSON_Delete(decline);
            }
        }
        g_event_flags |= P2P_EVENT_FRIENDS;
        return cJSON_CreateObject();
    }
    cJSON *outgoing = ensure_array(g_store, "outgoing");
    entry = request_find(outgoing, request_id);
    if (entry) {
        const cJSON *user =
            cJSON_GetObjectItemCaseSensitive(entry, "user");
        char peer_id[64] = "";
        if (cJSON_IsObject(user))
            copy_text(peer_id, sizeof(peer_id), jstr(user, "peerId", ""));
        array_remove_pointer(outgoing, entry);
        save_store();
        if (peer_id[0]) {
            cJSON *cancel = cJSON_CreateObject();
            if (cancel) {
                cJSON_AddStringToObject(cancel, "type", "friend_cancel");
                cJSON_AddNumberToObject(cancel, "requestId", request_id);
                send_json_to_peer(peer_id, cancel);
                cJSON_Delete(cancel);
            }
        }
        g_event_flags |= P2P_EVENT_FRIENDS;
        return cJSON_CreateObject();
    }
    set_error(client, "Friend request not found.");
    return NULL;
}

static cJSON *api_friend_remove(P2PClient *client, int user_id)
{
    cJSON *friends = ensure_array(g_store, "friends");
    cJSON *entry = friend_entry_find(friends, user_id);
    if (!entry) {
        set_error(client, "Friend not found.");
        return NULL;
    }
    char peer_id[64];
    copy_text(peer_id, sizeof(peer_id), jstr(entry, "peerId", ""));
    array_remove_pointer(friends, entry);
    dm_set_hidden(user_id, true);
    save_store();
    if (peer_id[0]) {
        cJSON *remove = cJSON_CreateObject();
        if (remove) {
            cJSON_AddStringToObject(remove, "type", "friend_remove");
            cJSON_AddNumberToObject(remove, "userId", g_self_user_id);
            send_json_to_peer(peer_id, remove);
            cJSON_Delete(remove);
        }
    }
    g_event_flags |= P2P_EVENT_FRIENDS;
    return cJSON_CreateObject();
}

static void remove_request_for_user(cJSON *array, int user_id)
{
    if (!cJSON_IsArray(array))
        return;
    cJSON *entry = request_find_user(array, user_id);
    while (entry) {
        array_remove_pointer(array, entry);
        entry = request_find_user(array, user_id);
    }
}

static cJSON *blocked_entry_payload(const cJSON *entry)
{
    cJSON *out = cJSON_CreateObject();
    if (!out || !entry)
        return out;
    cJSON_AddNumberToObject(out, "id", json_int(entry, "id", 0));
    cJSON_AddStringToObject(out, "displayName",
                            jstr(entry, "displayName", "Blocked user"));
    cJSON_AddStringToObject(out, "username", jstr(entry, "username", ""));
    cJSON_AddStringToObject(out, "peerId", jstr(entry, "peerId", ""));
    cJSON_AddStringToObject(out, "blockedAt", jstr(entry, "blockedAt", ""));
    return out;
}

static cJSON *api_blocks_get(void)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *items = cJSON_CreateArray();
    if (!root || !items) {
        cJSON_Delete(root);
        cJSON_Delete(items);
        return NULL;
    }
    cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, ensure_array(g_store, "blocked")) {
        cJSON *copy = blocked_entry_payload(entry);
        if (copy)
            cJSON_AddItemToArray(items, copy);
    }
    cJSON_AddItemToObject(root, "blocked", items);
    return root;
}

static cJSON *api_block_add(P2PClient *client, const cJSON *body)
{
    int user_id = json_int(body, "userId", json_int(body, "id", 0));
    if (user_id < 1) {
        set_error(client, "Invalid user.");
        return NULL;
    }
    if (user_id == g_self_user_id) {
        set_error(client, "You cannot block yourself.");
        return NULL;
    }
    cJSON *existing = blocked_entry_find(user_id);
    if (existing)
        return blocked_entry_payload(existing);

    char peer_id[64] = "";
    char name[64] = "";
    char username[64] = "";
    const char *body_peer = jstr(body, "peerId", "");
    const char *body_name = jstr(body, "displayName",
                                 jstr(body, "name", ""));
    const char *body_username = jstr(body, "username", "");
    copy_text(peer_id, sizeof(peer_id), body_peer);
    copy_text(name, sizeof(name), body_name);
    copy_text(username, sizeof(username), body_username);

    char lookup_peer[64] = "";
    char lookup_name[64] = "";
    char lookup_username[64] = "";
    if (lookup_known_peer_by_user(user_id, lookup_peer,
                                  sizeof(lookup_peer), lookup_name,
                                  sizeof(lookup_name), lookup_username,
                                  sizeof(lookup_username))) {
        if (!peer_id[0])
            copy_text(peer_id, sizeof(peer_id), lookup_peer);
        if (!name[0])
            copy_text(name, sizeof(name), lookup_name);
        if (!username[0])
            copy_text(username, sizeof(username), lookup_username);
    }
    cJSON *dm = dm_find_by_user_id(user_id);
    if (dm) {
        if (!peer_id[0])
            copy_text(peer_id, sizeof(peer_id),
                      jstr(dm, "peerPeerId", ""));
        if (!name[0])
            copy_text(name, sizeof(name), jstr(dm, "peerName", ""));
        if (!username[0])
            copy_text(username, sizeof(username),
                      jstr(dm, "peerUsername", ""));
    }
    cJSON *friend_entry =
        friend_entry_find(ensure_array(g_store, "friends"), user_id);
    if (friend_entry) {
        if (!peer_id[0])
            copy_text(peer_id, sizeof(peer_id),
                      jstr(friend_entry, "peerId", ""));
        if (!name[0])
            copy_text(name, sizeof(name),
                      jstr(friend_entry, "displayName", ""));
        if (!username[0])
            copy_text(username, sizeof(username),
                      jstr(friend_entry, "username", ""));
    }
    P2PPeer *live = peer_find_by_user_id(user_id);
    if (live) {
        if (!peer_id[0])
            copy_text(peer_id, sizeof(peer_id), live->peer_id);
        if (!name[0])
            copy_text(name, sizeof(name), live->display_name);
        if (!username[0])
            copy_text(username, sizeof(username), live->username);
    }
    if (!name[0])
        copy_text(name, sizeof(name), "Blocked user");

    char created[32];
    now_iso(created, sizeof(created));
    cJSON *entry = cJSON_CreateObject();
    if (!entry) {
        set_error(client, "Could not block this user.");
        return NULL;
    }
    cJSON_AddNumberToObject(entry, "id", user_id);
    cJSON_AddStringToObject(entry, "displayName", name);
    cJSON_AddStringToObject(entry, "username", username);
    cJSON_AddStringToObject(entry, "peerId", peer_id);
    cJSON_AddStringToObject(entry, "blockedAt", created);
    cJSON_AddItemToArray(ensure_array(g_store, "blocked"), entry);

    cJSON *friends = ensure_array(g_store, "friends");
    cJSON *friend_row = friend_entry_find(friends, user_id);
    if (friend_row)
        array_remove_pointer(friends, friend_row);
    remove_request_for_user(ensure_array(g_store, "incoming"), user_id);
    remove_request_for_user(ensure_array(g_store, "outgoing"), user_id);
    dm_set_hidden(user_id, true);
    for (int i = 0; i < P2P_MAX_CONNS; ++i) {
        P2PConn *c = &g_conns[i];
        if (!c->used)
            continue;
        if (c->user_id == user_id ||
            (peer_id[0] && strcmp(c->peer_id, peer_id) == 0))
            conn_close(c);
    }
    save_store();
    g_event_flags |= P2P_EVENT_FRIENDS | P2P_EVENT_CHANNELS |
                     P2P_EVENT_PRESENCE | P2P_EVENT_MESSAGES;
    cJSON *out = blocked_entry_payload(entry);
    if (out)
        cJSON_AddStringToObject(out, "status", "blocked");
    return out;
}

static cJSON *api_block_remove(P2PClient *client, int user_id)
{
    if (user_id < 1) {
        set_error(client, "Invalid user.");
        return NULL;
    }
    cJSON *entry = blocked_entry_find(user_id);
    if (!entry) {
        set_error(client, "Blocked user not found.");
        return NULL;
    }
    array_remove_pointer(ensure_array(g_store, "blocked"), entry);
    if (dm_find_by_user_id(user_id))
        dm_set_hidden(user_id, false);
    save_store();
    g_event_flags |= P2P_EVENT_FRIENDS | P2P_EVENT_CHANNELS |
                     P2P_EVENT_PRESENCE | P2P_EVENT_MESSAGES;
    return cJSON_CreateObject();
}

static int activity_compare_desc(const void *a, const void *b)
{
    const cJSON *ia = *(const cJSON *const *)a;
    const cJSON *ib = *(const cJSON *const *)b;
    int cmp = strcmp(jstr(ib, "createdAt", ""), jstr(ia, "createdAt", ""));
    if (cmp != 0)
        return cmp;
    int aid = json_int(ia, "id", 0);
    int bid = json_int(ib, "id", 0);
    return aid < bid ? 1 : (aid > bid ? -1 : 0);
}

static void short_iso_time(const char *iso, char *out, size_t out_size)
{
    if (iso && strlen(iso) >= 16 && iso[10] == 'T')
        snprintf(out, out_size, "%.2s:%.2s", iso + 11, iso + 14);
    else
        copy_text(out, out_size, "Recent");
}


static void activity_mark_cleared(cJSON *channel)
{
    const char *newest = "";
    cJSON *msg = NULL;
    cJSON_ArrayForEach(msg, channel_messages(channel)) {
        const char *created = jstr(msg, "createdAt", "");
        if (strcmp(created, newest) > 0)
            newest = created;
    }
    if (newest[0])
        jset_str(channel, "activityClearedAt", newest);
}

static bool activity_is_cleared(const cJSON *channel, const cJSON *msg)
{
    const char *cleared = jstr(channel, "activityClearedAt", "");
    return cleared[0] && strcmp(jstr(msg, "createdAt", ""), cleared) <= 0;
}

static cJSON *api_activity_clear(P2PClient *client)
{
    cJSON *guild = NULL, *channel = NULL, *dm = NULL;
    cJSON_ArrayForEach(guild, ensure_array(g_store, "guilds")) {
        cJSON_ArrayForEach(channel, cJSON_GetObjectItemCaseSensitive(
                                        guild, "channels"))
            activity_mark_cleared(channel);
    }
    cJSON_ArrayForEach(dm, ensure_array(g_store, "dms"))
        activity_mark_cleared(dm);
    if (!save_store_now()) {
        set_error(client, "Could not save the cleared activity.");
        return NULL;
    }
    return cJSON_CreateObject();
}

static cJSON *api_activity_get(void)
{
    cJSON *list[128];
    int count = 0;
    cJSON *guilds = ensure_array(g_store, "guilds");
    cJSON *guild = NULL;
    cJSON_ArrayForEach(guild, guilds) {
        cJSON *channels = cJSON_GetObjectItemCaseSensitive(guild, "channels");
        cJSON *channel = NULL;
        cJSON_ArrayForEach(channel, channels) {
            cJSON *messages = channel_messages(channel);
            cJSON *msg = NULL;
            cJSON_ArrayForEach(msg, messages) {
                if (count >= 128)
                    continue;
                if (json_int(msg, "senderId", 0) == g_self_user_id ||
                    blocked_user_id(json_int(msg, "senderId", 0)) ||
                    activity_is_cleared(channel, msg))
                    continue;
                cJSON *item = cJSON_CreateObject();
                if (!item)
                    continue;
                const cJSON *author =
                    cJSON_GetObjectItemCaseSensitive(msg, "author");
                cJSON_AddNumberToObject(item, "channelId",
                                        json_int(channel, "id", 0));
                cJSON_AddStringToObject(
                    item, "actorName",
                    jstr(author, "displayName", "Someone"));
                char detail[160];
                snprintf(detail, sizeof(detail), "#%.80s",
                         jstr(channel, "name", "channel"));
                cJSON_AddStringToObject(item, "detail", detail);
                char preview[160];
                message_preview(msg, preview, sizeof(preview));
                cJSON_AddStringToObject(item, "text", preview);
                char time_buf[24];
                short_iso_time(jstr(msg, "createdAt", ""), time_buf,
                               sizeof(time_buf));
                cJSON_AddStringToObject(item, "time", time_buf);
                cJSON_AddStringToObject(item, "createdAt",
                                        jstr(msg, "createdAt", ""));
                cJSON_AddNumberToObject(item, "id", json_int(msg, "id", 0));
                list[count++] = item;
            }
        }
    }
    cJSON *dms = ensure_array(g_store, "dms");
    cJSON *dm = NULL;
    cJSON_ArrayForEach(dm, dms) {
        if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(dm, "hidden")) ||
            blocked_user_id(json_int(dm, "peerUserId", 0)))
            continue;
        cJSON *messages = channel_messages(dm);
        cJSON *msg = NULL;
        cJSON_ArrayForEach(msg, messages) {
            if (count >= 128)
                continue;
            if (json_int(msg, "senderId", 0) == g_self_user_id ||
                blocked_user_id(json_int(msg, "senderId", 0)) ||
                activity_is_cleared(dm, msg))
                continue;
            cJSON *item = cJSON_CreateObject();
            if (!item)
                continue;
            const cJSON *author =
                cJSON_GetObjectItemCaseSensitive(msg, "author");
            cJSON_AddNumberToObject(item, "channelId", json_int(dm, "id", 0));
            cJSON_AddStringToObject(
                item, "actorName",
                jstr(author, "displayName", "Someone"));
            cJSON_AddStringToObject(item, "detail", "Direct message");
            char preview[160];
            message_preview(msg, preview, sizeof(preview));
            cJSON_AddStringToObject(item, "text", preview);
            char time_buf[24];
            short_iso_time(jstr(msg, "createdAt", ""), time_buf,
                           sizeof(time_buf));
            cJSON_AddStringToObject(item, "time", time_buf);
            cJSON_AddStringToObject(item, "createdAt",
                                    jstr(msg, "createdAt", ""));
            cJSON_AddNumberToObject(item, "id", json_int(msg, "id", 0));
            list[count++] = item;
        }
    }
    qsort(list, (size_t)count, sizeof(list[0]), activity_compare_desc);
    cJSON *root = cJSON_CreateObject();
    cJSON *out = cJSON_CreateArray();
    for (int i = 0; i < count && i < 64; ++i) {
        cJSON *item = list[i];
        cJSON_DeleteItemFromObjectCaseSensitive(item, "createdAt");
        cJSON_DeleteItemFromObjectCaseSensitive(item, "id");
        cJSON_AddItemToArray(out, item);
    }
    for (int i = 64; i < count; ++i)
        cJSON_Delete(list[i]);
    cJSON_AddItemToObject(root, "activity", out);
    return root;
}

static bool method_is(const char *method, const char *expected)
{
    return method && expected && strcasecmp(method, expected) == 0;
}

cJSON *p2p_request(P2PClient *client, const char *method, const char *path,
                   const cJSON *body)
{
    if (!client)
        return NULL;
    client->error[0] = '\0';
    if (!g_storage_ready)
        load_local_state();
    ensure_store_shape();
    if (!method || !path) {
        set_error(client, "Invalid local request.");
        return NULL;
    }
    const char *query = strchr(path, '?');
    char route[256];
    size_t route_len = query ? (size_t)(query - path) : strlen(path);
    if (route_len >= sizeof(route)) {
        set_error(client, "Request path is too long.");
        return NULL;
    }
    memcpy(route, path, route_len);
    route[route_len] = '\0';
    if (query)
        ++query;
    char tok[8][64];
    int n = split_route(route, tok, 8);
    if (n < 2 || strcmp(tok[0], "api") != 0) {
        set_error(client, "Unknown local route.");
        return NULL;
    }

    if (strcmp(tok[1], "health") == 0) {
        cJSON *out = cJSON_CreateObject();
        cJSON_AddStringToObject(out, "backend", "p2p");
        cJSON_AddStringToObject(out, "status", "ok");
        return out;
    }

    if (strcmp(tok[1], "peers") == 0) {
        if (n == 3 && strcmp(tok[2], "connect") == 0 &&
            method_is(method, "POST"))
            return api_peer_connect(client, body);
        set_error(client, "Unknown peer action.");
        return NULL;
    }

    if (strcmp(tok[1], "auth") == 0 && n >= 3) {
        if (method_is(method, "POST") &&
            (strcmp(tok[2], "register") == 0 ||
             strcmp(tok[2], "login") == 0))
            return api_auth(client, body);
        if (method_is(method, "POST") && strcmp(tok[2], "logout") == 0) {
            client->ready = false;
            client->token[0] = '\0';
            return cJSON_CreateObject();
        }
        set_error(client, "Unknown account action.");
        return NULL;
    }

    if (!g_identity || !g_self_peer_id[0]) {
        set_error(client, "Sign in to continue.");
        return NULL;
    }

    if (strcmp(tok[1], "me") == 0 && n == 2) {
        if (method_is(method, "GET"))
            return identity_response();
        if (method_is(method, "PATCH")) {
            const char *presence = jstr(body, "presence", NULL);
            if (presence) {
                if (strcmp(presence, "online") == 0 ||
                    strcmp(presence, "idle") == 0 ||
                    strcmp(presence, "dnd") == 0) {
                    jset_str(g_identity, "presence", presence);
                    copy_text(g_self_presence, sizeof(g_self_presence),
                              presence);

                    for (int i = 0; i < P2P_MAX_CONNS; ++i)
                        g_conns[i].last_ping = 0;
                }
            }
            if (cJSON_GetObjectItemCaseSensitive(body, "notificationsEnabled"))
                jset_bool(g_identity, "notificationsEnabled",
                          jbool(body, "notificationsEnabled", true));
            save_identity();
            g_last_announce = 0;
            return identity_response();
        }
        set_error(client, "Unsupported account method.");
        return NULL;
    }

    if (strcmp(tok[1], "guilds") == 0) {
        if (n == 2 && method_is(method, "GET"))
            return api_guilds_get();
        if (n == 2 && method_is(method, "POST"))
            return api_guild_create(client, body);
        if (n == 4 && strcmp(tok[3], "channels") == 0 &&
            method_is(method, "POST"))
            return api_channel_create(client, parse_int_token(tok[2]), body);
        if (n == 4 && strcmp(tok[3], "members") == 0 &&
            method_is(method, "GET")) {
            int guild_id = parse_int_token(tok[2]);
            cJSON *result = api_guild_members(guild_id);
            if (!result)
                set_error(client, "Server not found.");
            return result;
        }
        set_error(client, "Unknown server action.");
        return NULL;
    }

    if (strcmp(tok[1], "dms") == 0 && n == 2) {
        if (method_is(method, "GET"))
            return api_dms_get();
        if (method_is(method, "POST"))
            return api_dm_create(client, body);
        set_error(client, "Unsupported direct message action.");
        return NULL;
    }

    if (strcmp(tok[1], "channels") == 0 && n >= 4) {
        int channel_id = parse_int_token(tok[2]);
        if (channel_id < 1) {
            set_error(client, "Invalid channel.");
            return NULL;
        }
        if (strcmp(tok[3], "messages") == 0 && n == 4) {
            if (method_is(method, "GET")) {
                int limit = query_int_value(query, "limit", 50);
                cJSON *result = api_channel_messages_get(channel_id, limit, body);
                if (!result)
                    set_error(client, "Channel not found.");
                return result;
            }
            if (method_is(method, "POST"))
                return api_channel_message_create(client, channel_id, body);
        }
        if (strcmp(tok[3], "read") == 0 && n == 4 &&
            method_is(method, "POST"))
            return api_channel_mark_read(client, channel_id);
        if (strcmp(tok[3], "typing") == 0 && n == 4 &&
            method_is(method, "POST"))
            return api_channel_typing(channel_id);
        if (strcmp(tok[3], "invites") == 0 && n == 4 &&
            method_is(method, "POST"))
            return api_channel_invite(client, channel_id, body);
        if (strcmp(tok[3], "voice") == 0 && n == 5) {
            if (strcmp(tok[4], "join") == 0 && method_is(method, "POST")) {
                cJSON *result = api_voice_join(channel_id);
                if (!result)
                    set_error(client, "Voice room not found.");
                return result;
            }
            if (strcmp(tok[4], "leave") == 0 && method_is(method, "POST"))
                return api_voice_leave(channel_id);
            if (strcmp(tok[4], "participants") == 0 &&
                method_is(method, "GET")) {
                cJSON *root = cJSON_CreateObject();
                cJSON *participants = voice_participants_array(channel_id);
                cJSON_AddItemToObject(root, "participants",
                                      participants ? participants
                                                   : cJSON_CreateArray());
                return root;
            }
        }
        set_error(client, "Unknown channel action.");
        return NULL;
    }

    if (strcmp(tok[1], "messages") == 0 && n >= 3) {
        int message_id = parse_int_token(tok[2]);
        if (message_id < 1) {
            set_error(client, "Invalid message.");
            return NULL;
        }
        if (n == 3) {
            if (method_is(method, "PATCH"))
                return api_message_update(client, message_id, body, false,
                                          false);
            if (method_is(method, "DELETE"))
                return api_message_delete(client, message_id);
        }
        if (n == 4 && strcmp(tok[3], "pin") == 0) {
            if (method_is(method, "PUT"))
                return api_message_update(client, message_id, NULL, true,
                                          true);
            if (method_is(method, "DELETE"))
                return api_message_update(client, message_id, NULL, true,
                                          false);
        }
        set_error(client, "Unknown message action.");
        return NULL;
    }

    if (strcmp(tok[1], "blocks") == 0) {
        if (n == 2 && method_is(method, "GET"))
            return api_blocks_get();
        if (n == 2 && method_is(method, "POST"))
            return api_block_add(client, body);
        if (n == 3 && method_is(method, "DELETE")) {
            int user_id = parse_int_token(tok[2]);
            if (user_id < 1) {
                set_error(client, "Invalid user.");
                return NULL;
            }
            return api_block_remove(client, user_id);
        }
        set_error(client, "Unknown block action.");
        return NULL;
    }

    if (strcmp(tok[1], "friends") == 0) {
        if (n == 2 && method_is(method, "GET"))
            return api_friends_get();
        if (n == 3 && strcmp(tok[2], "qr") == 0 && method_is(method, "GET"))
            return api_friend_qr_get(client);
        if (n == 3 && strcmp(tok[2], "qr") == 0 && method_is(method, "POST"))
            return api_friend_qr_add(client, body);
        if (n == 3 && strcmp(tok[2], "requests") == 0 &&
            method_is(method, "POST"))
            return api_friend_request_create(client, body);
        if (n == 5 && strcmp(tok[2], "requests") == 0 &&
            strcmp(tok[4], "accept") == 0 && method_is(method, "POST")) {
            int request_id = parse_int_token(tok[3]);
            if (request_id < 1) {
                set_error(client, "Invalid friend request.");
                return NULL;
            }
            return api_friend_request_accept(client, request_id);
        }
        if (n == 4 && strcmp(tok[2], "requests") == 0 &&
            method_is(method, "DELETE")) {
            int request_id = parse_int_token(tok[3]);
            if (request_id < 1) {
                set_error(client, "Invalid friend request.");
                return NULL;
            }
            return api_friend_request_delete(client, request_id);
        }
        if (n == 3 && method_is(method, "DELETE")) {
            int user_id = parse_int_token(tok[2]);
            if (user_id < 1) {
                set_error(client, "Invalid friend.");
                return NULL;
            }
            return api_friend_remove(client, user_id);
        }
        set_error(client, "Unknown friend action.");
        return NULL;
    }

    if (strcmp(tok[1], "activity") == 0 && n == 2 &&
        method_is(method, "GET"))
        return api_activity_get();
    if (strcmp(tok[1], "activity") == 0 && n == 2 &&
        method_is(method, "DELETE"))
        return api_activity_clear(client);

    if (strcmp(tok[1], "voice") == 0 && n == 3 &&
        strcmp(tok[2], "state") == 0 && method_is(method, "PATCH"))
        return api_voice_state_update(body);

    set_error(client, "Unknown local route.");
    return NULL;
}


static const char *guess_content_type(const char *filename)
{
    const char *dot = filename ? strrchr(filename, '.') : NULL;
    if (!dot)
        return "application/octet-stream";
    if (strcasecmp(dot, ".png") == 0)
        return "image/png";
    if (strcasecmp(dot, ".jpg") == 0 || strcasecmp(dot, ".jpeg") == 0)
        return "image/jpeg";
    if (strcasecmp(dot, ".gif") == 0)
        return "image/gif";
    if (strcasecmp(dot, ".webp") == 0)
        return "image/webp";
    if (strcasecmp(dot, ".txt") == 0)
        return "text/plain";
    if (strcasecmp(dot, ".json") == 0)
        return "application/json";
    if (strcasecmp(dot, ".pdf") == 0)
        return "application/pdf";
    return "application/octet-stream";
}

static cJSON *upload_file(P2PClient *client, const char *file_path,
                          const char *as_name)
{
    if (!client)
        return NULL;
    client->error[0] = '\0';
    if (!g_identity || !g_self_peer_id[0]) {
        set_error(client, "Sign in to attach files.");
        return NULL;
    }
    if (!file_path || !file_path[0]) {
        set_error(client, "Enter a file path to attach.");
        return NULL;
    }
#if defined(__EMSCRIPTEN__)
    (void)guess_content_type;
    set_error(client,
              "Attachments need local file access; use the Linux or Android app.");
    return NULL;
#else
    struct stat st;
    if (stat(file_path, &st) != 0 || !S_ISREG(st.st_mode)) {
        set_error(client, "Could not read that file.");
        return NULL;
    }
    if (st.st_size > FILE_MAX) {
        set_error(client, "Files can be at most 100 MB.");
        return NULL;
    }
    size_t size = (size_t)st.st_size;
    char filename[96];
    sanitize_filename(as_name ? as_name : file_path, filename, sizeof(filename));

    int id = store_next_id();
    char dir[600];
    snprintf(dir, sizeof(dir), "%s/attachments", g_data_dir);
    if (!mkdir_p(dir)) {
        set_error(client, "Could not create the local attachments folder.");
        return NULL;
    }
    char stored_name[160];
    snprintf(stored_name, sizeof(stored_name), "%d_%s", id, filename);
    char dest[800];
    snprintf(dest, sizeof(dest), "%s/%s", dir, stored_name);
    if (!att_convert(file_path, dest, true)) {
        set_error(client, "Could not save the attachment locally.");
        return NULL;
    }

    const char *content_type = guess_content_type(filename);
    cJSON *entry = cJSON_CreateObject();
    if (!entry) {
        set_error(client, "Out of memory saving the attachment.");
        return NULL;
    }
    cJSON_AddNumberToObject(entry, "id", id);
    cJSON_AddStringToObject(entry, "filename", filename);
    cJSON_AddStringToObject(entry, "storedName", stored_name);
    cJSON_AddStringToObject(entry, "contentType", content_type);
    cJSON_AddNumberToObject(entry, "size", (double)size);
    cJSON *attachments = ensure_array(g_store, "attachments");
    cJSON_AddItemToArray(attachments, entry);
    save_store();

    cJSON *out = cJSON_CreateObject();
    cJSON_AddNumberToObject(out, "id", id);
    cJSON_AddStringToObject(out, "filename", filename);
    cJSON_AddStringToObject(out, "contentType", content_type);
    cJSON_AddNumberToObject(out, "size", (double)size);
    char url[256];
    snprintf(url, sizeof(url), "aroma-attachment://%d/%s", id, filename);
    cJSON_AddStringToObject(out, "url", url);
    return out;
#endif
}

cJSON *p2p_upload_file(P2PClient *client, const char *file_path)
{
    set_busy(true);
    cJSON *result = upload_file(client, file_path, NULL);
    set_busy(false);
    return result;
}


bool p2p_connect(P2PClient *client)
{
    if (!client)
        return false;
    copy_text(client->base_url, sizeof(client->base_url), "p2p://local");
    client->token[0] = '\0';
    client->error[0] = '\0';
    client->ready = false;
    load_local_state();
    ensure_store_shape();
    att_sweep("open", true);
    att_sweep("attachments", false);
    att_sweep("downloads", false);
    if (g_identity) {
        sync_self_from_identity();
        ensure_friend_token();
        if (g_self_peer_id[0] && g_self_user_id > 0) {
            snprintf(client->token, sizeof(client->token), "p2p:%s",
                     g_self_peer_id);
            client->ready = true;
        }
    }
    if (!g_identity)
        network_init();
    return true;
}

const char *p2p_error(const P2PClient *client)
{
    return client && client->error[0] ? client->error : "";
}

void p2p_set_busy_hook(P2PBusyHook hook)
{
    g_busy_hook = hook;
}

bool p2p_get_peer_id_by_user_id(int user_id, char *out, size_t out_size)
{
    if (out && out_size > 0)
        out[0] = '\0';
    if (user_id < 1 || !out || out_size == 0)
        return false;
    for (int i = 0; i < P2P_MAX_PEERS; ++i) {
        if (g_peers[i].used && g_peers[i].user_id == user_id &&
            g_peers[i].peer_id[0]) {
            copy_text(out, out_size, g_peers[i].peer_id);
            return true;
        }
    }
    if (g_store) {
        cJSON *friends = ensure_array(g_store, "friends");
        cJSON *it = NULL;
        cJSON_ArrayForEach(it, friends) {
            if (json_int(it, "id", 0) == user_id ||
                json_int(it, "userId", 0) == user_id) {
                const char *pid = jstr(it, "peerId", "");
                if (pid[0]) {
                    copy_text(out, out_size, pid);
                    return true;
                }
            }
        }
    }
    return false;
}

bool p2p_get_peer_fingerprint(const char *peer_id,
                              char *out_fp, size_t out_fp_size,
                              bool *out_verified)
{
    if (out_fp && out_fp_size > 0)
        out_fp[0] = '\0';
    if (out_verified)
        *out_verified = false;
    if (!peer_id || !is_valid_peer_id(peer_id) || !g_store)
        return false;
    cJSON *known = ensure_array(g_store, "knownPeers");
    cJSON *it = NULL;
    cJSON_ArrayForEach(it, known) {
        if (strcmp(jstr(it, "peerId", ""), peer_id) == 0) {
            const char *fp = jstr(it, "pinnedFp", "");
            if (!fp[0]) {
                const char *pub_b64 = jstr(it, "pinnedPub", "");
                uint8_t pub[E2EE_KEY_LEN + 4];
                if (pub_b64[0] &&
                    e2ee_base64_decode(pub_b64, pub, sizeof(pub)) == E2EE_KEY_LEN) {
                    char computed[24];
                    e2ee_key_fingerprint(pub, computed, sizeof(computed));
                    jset_str(it, "pinnedFp", computed);
                    save_store();
                    if (out_fp && out_fp_size > 0)
                        copy_text(out_fp, out_fp_size, computed);
                    if (out_verified)
                        *out_verified = jbool(it, "verified", false);
                    return true;
                }
                return false;
            }
            if (out_fp && out_fp_size > 0)
                copy_text(out_fp, out_fp_size, fp);
            if (out_verified)
                *out_verified = jbool(it, "verified", false);
            return true;
        }
    }
    return false;
}

bool p2p_verify_peer_fingerprint(const char *peer_id, const char *expected_fp)
{
    if (!peer_id || !is_valid_peer_id(peer_id) || !expected_fp ||
        strlen(expected_fp) != 16 || !g_store)
        return false;
    cJSON *known = ensure_array(g_store, "knownPeers");
    cJSON *it = NULL;
    cJSON_ArrayForEach(it, known) {
        if (strcmp(jstr(it, "peerId", ""), peer_id) == 0) {
            char current_fp[24] = "";
            if (!p2p_get_peer_fingerprint(peer_id, current_fp,
                                          sizeof(current_fp), NULL))
                return false;
            if (!e2ee_ct_equal((const uint8_t *)current_fp,
                               (const uint8_t *)expected_fp, 16))
                return false;
            jset_bool(it, "verified", true);
            save_store();
            return true;
        }
    }
    return false;
}

void p2p_shutdown(P2PClient *client)
{
    att_sweep("open", true);
    nat_close();
#if !defined(__EMSCRIPTEN__)
    writer_stop();
    if (writer_take_failure())
        g_store_dirty = true;
#endif
    if (g_store_dirty)
        save_store_now();
    if (g_identity_dirty)
        save_identity();
#if !defined(__EMSCRIPTEN__)
    for (int i = 0; i < P2P_MAX_CONNS; ++i) {
        if (g_conns[i].used)
            conn_close(&g_conns[i]);
    }
    if (g_udp_fd >= 0) {
        close(g_udp_fd);
        g_udp_fd = -1;
    }
    if (g_tcp_fd >= 0) {
        close(g_tcp_fd);
        g_tcp_fd = -1;
    }
#endif
#ifdef _WIN32
    if (g_network_ready)
        WSACleanup();
#endif
    for (int i = 0; i < P2P_MAX_INCOMING_SIGNALS; ++i) {
        free(g_incoming_signals[i]);
        g_incoming_signals[i] = NULL;
    }
    g_incoming_signal_head = 0;
    g_incoming_signal_count = 0;
    for (int i = 0; i < P2P_MAX_PENDING_SIGNALS; ++i) {
        free(g_pending_signals[i].payload);
        memset(&g_pending_signals[i], 0, sizeof(g_pending_signals[i]));
    }
    free(g_voice_participants_cache);
    g_voice_participants_cache = NULL;
#if !defined(__EMSCRIPTEN__)
    local_db_close();
#endif
    cJSON_Delete(g_store);
    cJSON_Delete(g_identity);
    g_store = NULL;
    g_identity = NULL;
    g_storage_ready = false;
    g_network_ready = false;
    g_self_peer_id[0] = '\0';
    g_self_user_id = 0;
    g_self_voice_channel = 0;
    g_ring_channel = 0;
    g_self_voice_session[0] = '\0';
    g_data_dir[0] = '\0';
    g_event_flags = 0;
    if (client) {
        client->ready = false;
        client->token[0] = '\0';
    }
}

bool p2p_factory_reset(P2PClient *client)
{
    if (!client)
        return false;
    p2p_log("Factory reset: wiping local identity and conversations");

#if !defined(__EMSCRIPTEN__)

    for (int i = 0; i < P2P_MAX_CONNS; ++i) {
        if (g_conns[i].used)
            conn_close(&g_conns[i]);
    }
    if (g_udp_fd >= 0) {
        close(g_udp_fd);
        g_udp_fd = -1;
    }
    if (g_tcp_fd >= 0) {
        close(g_tcp_fd);
        g_tcp_fd = -1;
    }
#endif
    for (int i = 0; i < P2P_MAX_INCOMING_SIGNALS; ++i) {
        free(g_incoming_signals[i]);
        g_incoming_signals[i] = NULL;
    }
    g_incoming_signal_head = 0;
    g_incoming_signal_count = 0;
    for (int i = 0; i < P2P_MAX_PENDING_SIGNALS; ++i) {
        free(g_pending_signals[i].payload);
        memset(&g_pending_signals[i], 0, sizeof(g_pending_signals[i]));
    }
    free(g_voice_participants_cache);
    g_voice_participants_cache = NULL;
    memset(g_peers, 0, sizeof(g_peers));

    cJSON_Delete(g_store);
    cJSON_Delete(g_identity);
    g_store = NULL;
    g_identity = NULL;
    g_store_dirty = false;
    g_identity_dirty = false;
    g_storage_ready = false;
    g_network_ready = false;
    g_self_peer_id[0] = '\0';
    g_self_user_id = 0;
    g_self_display_name[0] = '\0';
    g_self_username[0] = '\0';
    g_self_email[0] = '\0';
    g_self_about[0] = '\0';
    copy_text(g_self_accent_color, sizeof(g_self_accent_color), "#FFB68C");
    copy_text(g_self_presence, sizeof(g_self_presence), "online");
    g_self_voice_channel = 0;
    g_ring_channel = 0;
    g_self_voice_session[0] = '\0';
    g_event_flags = 0;
    g_save_due = 0;
    g_typing_pending = false;
    g_tcp_port = 0;
#if !defined(__EMSCRIPTEN__)
    memset(&g_dl, 0, sizeof(g_dl));
    nat_forget();
#endif

    resolve_data_dir();

#if defined(__EMSCRIPTEN__)
    aroma_p2p_web_remove("aroma_community_chat_v1_identity");
    aroma_p2p_web_remove("aroma_community_chat_v1_conversations");
#else
    writer_stop();
    (void)writer_take_failure();
    local_db_close();
    if (g_data_dir[0]) {
        /* Drop the wrapped vault key and keystore alias before a fresh
         * profile recreates them on the next load. */
        (void)vault_wipe(g_data_dir);
        char path[640];
        snprintf(path, sizeof(path), "%s/aroma_community_chat.db", g_data_dir);
        unlink(path);
        snprintf(path, sizeof(path), "%s/aroma_community_chat.db-wal",
                 g_data_dir);
        unlink(path);
        snprintf(path, sizeof(path), "%s/aroma_community_chat.db-shm",
                 g_data_dir);
        unlink(path);
        snprintf(path, sizeof(path), "%s/aroma_community_chat.db.damaged",
                 g_data_dir);
        unlink(path);
        snprintf(path, sizeof(path), "%s/identity.json", g_data_dir);
        unlink(path);
        snprintf(path, sizeof(path), "%s/conversations.json", g_data_dir);
        unlink(path);
        snprintf(path, sizeof(path), "%s/identity.json.migrated", g_data_dir);
        unlink(path);
        snprintf(path, sizeof(path), "%s/conversations.json.migrated",
                 g_data_dir);
        unlink(path);

        /* received files and readable copies must not survive a reset */
        const char *extra[] = {"downloads", "open"};
        for (int i = 0; i < 2; ++i) {
            char extra_dir[600];
            att_sweep(extra[i], true);
            snprintf(extra_dir, sizeof(extra_dir), "%s/%s", g_data_dir, extra[i]);
            rmdir(extra_dir);
        }

        char attach_dir[600];
        snprintf(attach_dir, sizeof(attach_dir), "%s/attachments", g_data_dir);
        {

#if defined(__linux__) || defined(_WIN32)
            DIR *dir = opendir(attach_dir);
            if (dir) {
                struct dirent *ent;
                while ((ent = readdir(dir)) != NULL) {
                    if (ent->d_name[0] == '.')
                        continue;
                    char file[900];
                    snprintf(file, sizeof(file), "%s/%s", attach_dir,
                             ent->d_name);
                    unlink(file);
                }
                closedir(dir);
            }
#endif
            rmdir(attach_dir);
        }
    }
#endif

    client->ready = false;
    client->token[0] = '\0';
    client->error[0] = '\0';
    copy_text(client->base_url, sizeof(client->base_url), "p2p://local");


    load_local_state();
    ensure_store_shape();
    network_init();
    return true;
}
char *p2p_voice_data(int channel_id, int message_id)
{
    cJSON *channel = channel_find_any(channel_id, NULL, NULL);
    if (!channel)
        return NULL;
    cJSON *msg = message_find_in_array(channel_messages(channel), message_id, NULL);
    const char *voice = msg ? jstr(msg, "voice", "") : "";
    return voice[0] ? strdup(voice) : NULL;
}
int p2p_forward_message(P2PClient *client, int source_channel, int message_id,
                        int dest_channel)
{
    if (!client)
        return -1;
    client->error[0] = '\0';
    cJSON *source = channel_find_any(source_channel, NULL, NULL);
    cJSON *msg = source ? message_find_in_array(channel_messages(source),
                                                message_id, NULL)
                        : NULL;
    cJSON *dest = channel_find_any(dest_channel, NULL, NULL);
    if (!msg) {
        set_error(client, "That message is no longer available.");
        return -1;
    }
    if (!dest || strcmp(jstr(dest, "kind", ""), "voice") == 0) {
        set_error(client, "Pick a text conversation to forward to.");
        return -1;
    }
    if (jbool(msg, "missedCall", false)) {
        set_error(client, "Call notices can't be forwarded.");
        return -1;
    }
    const char *voice = jstr(msg, "voice", "");
    int voice_ms = json_int(msg, "voiceMs", 0);
    if (voice_ms > 0 && !voice[0]) {
        set_error(client, "The audio of that voice message is no longer stored.");
        return -1;
    }


    cJSON *files = cJSON_GetObjectItemCaseSensitive(msg, "attachments");
    int count = cJSON_GetArraySize(files);
    char path[1024];
    for (int i = 0; i < count; ++i) {
        int state = p2p_attachment(source_channel, message_id, i, path,
                                   sizeof(path));

        if (state == 0 || (state < 0 && g_dl.id && time(NULL) - g_dl.last < 60))
            return 0;
        if (state < 0 || access(path, R_OK) != 0) {
            set_error(client, "File unavailable. Its sender must be online.");
            return -1;
        }
    }

    cJSON *body = cJSON_CreateObject();
    cJSON *ids = body ? cJSON_AddArrayToObject(body, "attachmentIds") : NULL;
    if (!ids) {
        cJSON_Delete(body);
        set_error(client, "Out of memory forwarding the message.");
        return -1;
    }
    bool own = json_int(msg, "senderId", 0) == g_self_user_id;
    for (int i = 0; i < count; ++i) {
        const cJSON *file = cJSON_GetArrayItem(files, i);
        int id = json_int(file, "id", 0);
        if (!own) {

            if (p2p_attachment(source_channel, message_id, i, path,
                               sizeof(path)) != 1) {
                cJSON_Delete(body);
                set_error(client, "Could not read the file to forward.");
                return -1;
            }
            cJSON *copy = upload_file(client, path,
                                      jstr(file, "filename", "attachment"));
            if (!copy) {
                cJSON_Delete(body);
                set_error(client,
                          "Could not copy the file (the limit is 100 MB).");
                return -1;
            }
            id = json_int(copy, "id", 0);
            cJSON_Delete(copy);
        }
        cJSON_AddItemToArray(ids, cJSON_CreateNumber(id));
    }

    const char *content = jstr(msg, "content", "");
    if (!content[0] && voice_ms > 0)
        content = "Voice message";
    cJSON_AddStringToObject(body, "content", content);
    if (voice_ms > 0) {
        cJSON_AddStringToObject(body, "voice", voice);
        cJSON_AddNumberToObject(body, "voiceMs", voice_ms);
    }
    char route[96];
    snprintf(route, sizeof(route), "/api/channels/%d/messages", dest_channel);
    cJSON *result = p2p_request(client, "POST", route, body);
    cJSON_Delete(body);
    if (!result)
        return -1;
    cJSON_Delete(result);
    return 1;
}
