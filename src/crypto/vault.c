#define _POSIX_C_SOURCE 200809L
#include "vault.h"

#include <sodium.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#if !defined(_WIN32)
#include <unistd.h>
#endif

#if defined(__ANDROID__)
#include <jni.h>
#include <aroma_android.h>
#elif defined(__linux__)
#include <dlfcn.h>
#elif defined(_WIN32)
#include <windows.h>
#include <wincrypt.h>
#include <sddl.h>
#endif

#define VAULT_KEY_LEN 32U
#define VAULT_NONCE_LEN 24U
#define VAULT_TAG_LEN 16U
#define VAULT_MAX_FILE (16U * 1024U * 1024U)

static pthread_mutex_t g_vault_lock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t g_vault_master[VAULT_KEY_LEN];
static bool g_vault_mlocked = false;
static char g_vault_dir[512];
static bool g_vault_ready = false;

static bool is_safe_name(const char *name)
{
    if (!name || !name[0] || strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
        return false;
    for (const unsigned char *p = (const unsigned char *)name; *p; ++p) {
        if (*p == '/' || *p == '\\' || *p < 0x20 || *p == 0x7f)
            return false;
    }
    return strstr(name, "..") == NULL;
}

static void vault_clear_master_locked(void)
{
    sodium_memzero(g_vault_master, sizeof(g_vault_master));
    if (g_vault_mlocked) {
        sodium_munlock(g_vault_master, sizeof(g_vault_master));
        g_vault_mlocked = false;
    }
}

static void vault_mlock_master_locked(void)
{
    if (!g_vault_mlocked) {
        if (sodium_mlock(g_vault_master, sizeof(g_vault_master)) == 0)
            g_vault_mlocked = true;
    }
}

static void set_error(char *error, size_t error_size, const char *message)
{
    if (error && error_size)
        snprintf(error, error_size, "%s", message ? message : "vault error");
}

static bool path_join(char *out, size_t out_size, const char *dir,
                      const char *name)
{
    if (!out || out_size == 0 || !dir || !name)
        return false;
    int n = snprintf(out, out_size, "%s/%s", dir, name);
    return n > 0 && (size_t)n < out_size;
}

static bool existing_encrypted_state_present(const char *dir)
{
    char p[700];
    if (!path_join(p, sizeof(p), dir, "identity.key"))
        return false;
#if defined(_WIN32)
    DWORD attr = GetFileAttributesA(p);
    return attr != INVALID_FILE_ATTRIBUTES;
#else
    struct stat st;
    return lstat(p, &st) == 0;
#endif
}

#if !defined(_WIN32)
static bool write_all_fd(int fd, const uint8_t *data, size_t len)
{
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, data + off, len - off);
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

static bool read_file_bounded(const char *path, size_t max_len,
                              uint8_t **out, size_t *out_len,
                              bool *missing)
{
    if (missing)
        *missing = false;
    if (!out || !out_len)
        return false;
    *out = NULL;
    *out_len = 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        if (missing && errno == ENOENT) {
            *missing = true;
            return true;
        }
        return false;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        (uint64_t)st.st_size > max_len) {
        close(fd);
        return false;
    }
    size_t len = (size_t)st.st_size;
    uint8_t *buf = len ? malloc(len) : malloc(1);
    if (!buf) {
        close(fd);
        return false;
    }
    size_t off = 0;
    while (off < len) {
        ssize_t n = read(fd, buf + off, len - off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            sodium_memzero(buf, len);
            free(buf);
            close(fd);
            return false;
        }
        if (n == 0) {
            sodium_memzero(buf, len);
            free(buf);
            close(fd);
            return false;
        }
        off += (size_t)n;
    }
    close(fd);
    *out = buf;
    *out_len = len;
    return true;
}

static bool write_file_atomic(const char *path, const uint8_t *data,
                              size_t len, bool private_mode)
{
    uint8_t rnd[8];
    char hex[17];
    randombytes_buf(rnd, sizeof(rnd));
    sodium_bin2hex(hex, sizeof(hex), rnd, sizeof(rnd));
    char tmp[720];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp.%ld.%s", path, (long)getpid(), hex);
    if (n <= 0 || (size_t)n >= sizeof(tmp))
        return false;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
                  private_mode ? 0600 : 0644);
    if (fd < 0)
        return false;
    bool ok = write_all_fd(fd, data, len);
    if (ok && private_mode)
        ok = fchmod(fd, 0600) == 0;
    if (ok)
        ok = fsync(fd) == 0;
    if (close(fd) != 0)
        ok = false;
    if (ok) {
        ok = rename(tmp, path) == 0;
        if (ok) {
            char dirbuf[700];
            snprintf(dirbuf, sizeof(dirbuf), "%s", path);
            char *slash = strrchr(dirbuf, '/');
            if (slash) {
                *slash = '\0';
                int dfd = open(dirbuf[0] ? dirbuf : ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
                if (dfd >= 0) {
                    (void)fsync(dfd);
                    close(dfd);
                }
            }
        }
    }
    if (!ok)
        unlink(tmp);
    return ok;
}
#endif

static bool new_master_key(uint8_t out[VAULT_KEY_LEN])
{
    if (sodium_init() < 0)
        return false;
    randombytes_buf(out, VAULT_KEY_LEN);
    return true;
}

#if defined(__ANDROID__)
static bool jni_get_helper(JNIEnv **env_out, jobject *activity_out,
                           jclass *helper_out, int *detached_out)
{
    *env_out = NULL;
    *activity_out = NULL;
    *helper_out = NULL;
    *detached_out = 0;
    JavaVM *vm = aroma_android_get_jvm();
    jobject activity = aroma_android_get_activity();
    if (!vm || !activity)
        return false;
    JNIEnv *env = NULL;
    jint st = (*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6);
    if (st == JNI_EDETACHED) {
        if ((*vm)->AttachCurrentThread(vm, &env, NULL) != JNI_OK || !env)
            return false;
        *detached_out = 1;
    } else if (st != JNI_OK || !env) {
        return false;
    }
    jclass act_cls = (*env)->GetObjectClass(env, activity);
    if (!act_cls)
        goto fail;
    jmethodID get_cl = (*env)->GetMethodID(env, act_cls, "getClassLoader",
                                           "()Ljava/lang/ClassLoader;");
    jobject cl = get_cl ? (*env)->CallObjectMethod(env, activity, get_cl) : NULL;
    (*env)->DeleteLocalRef(env, act_cls);
    if (!cl)
        goto fail;
    jclass cl_cls = (*env)->GetObjectClass(env, cl);
    jmethodID load_cls = cl_cls ? (*env)->GetMethodID(
        env, cl_cls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;") : NULL;
    jstring name = load_cls ? (*env)->NewStringUTF(
        env, "com.example.aromacommunitychat.AromaHelper") : NULL;
    jclass helper = name ? (jclass)(*env)->CallObjectMethod(env, cl, load_cls, name) : NULL;
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        helper = NULL;
    }
    if (name)
        (*env)->DeleteLocalRef(env, name);
    if (cl_cls)
        (*env)->DeleteLocalRef(env, cl_cls);
    (*env)->DeleteLocalRef(env, cl);
    if (!helper)
        goto fail;
    *env_out = env;
    *activity_out = activity;
    *helper_out = helper;
    return true;
fail:
    if (*detached_out) {
        (*vm)->DetachCurrentThread(vm);
        *detached_out = 0;
    }
    return false;
}

static void jni_finish(JNIEnv *env, jclass helper, int detached)
{
    if (env && helper)
        (*env)->DeleteLocalRef(env, helper);
    if (detached) {
        JavaVM *vm = aroma_android_get_jvm();
        if (vm)
            (*vm)->DetachCurrentThread(vm);
    }
}

static int android_keystore_call(const char *method, const uint8_t *in,
                                 size_t in_len, uint8_t **out, size_t *out_len)
{
    if (out)
        *out = NULL;
    if (out_len)
        *out_len = 0;
    JNIEnv *env = NULL;
    jobject activity = NULL;
    jclass helper = NULL;
    int detached = 0;
    if (!jni_get_helper(&env, &activity, &helper, &detached))
        return -1;
    int result = -1;
    jmethodID mid = (*env)->GetStaticMethodID(env, helper, method, "([B)[B");
    if (!mid) {
        if ((*env)->ExceptionCheck(env))
            (*env)->ExceptionClear(env);
        goto done;
    }
    jbyteArray arr = (*env)->NewByteArray(env, (jsize)in_len);
    if (!arr)
        goto done;
    if (in_len)
        (*env)->SetByteArrayRegion(env, arr, 0, (jsize)in_len,
                                   (const jbyte *)in);
    jbyteArray wrapped = (jbyteArray)(*env)->CallStaticObjectMethod(
        env, helper, mid, arr);
    (*env)->DeleteLocalRef(env, arr);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        wrapped = NULL;
    }
    if (wrapped) {
        jsize n = (*env)->GetArrayLength(env, wrapped);
        if (n > 0 && n <= 4096 && out && out_len) {
            uint8_t *buf = malloc((size_t)n);
            if (buf) {
                (*env)->GetByteArrayRegion(env, wrapped, 0, n, (jbyte *)buf);
                if ((*env)->ExceptionCheck(env)) {
                    (*env)->ExceptionClear(env);
                    sodium_memzero(buf, (size_t)n);
                    free(buf);
                } else {
                    *out = buf;
                    *out_len = (size_t)n;
                    result = 0;
                }
            }
        }
        (*env)->DeleteLocalRef(env, wrapped);
    }
done:
    jni_finish(env, helper, detached);
    return result;
}

static bool android_init_master(char *error, size_t error_size)
{
    char path[700];
    if (!path_join(path, sizeof(path), g_vault_dir, "vault.key")) {
        set_error(error, error_size, "Vault path is too long");
        return false;
    }
    uint8_t *blob = NULL;
    size_t blob_len = 0;
    bool missing = false;
    if (!read_file_bounded(path, 4096, &blob, &blob_len, &missing)) {
        set_error(error, error_size, "Could not read wrapped vault key");
        return false;
    }
    if (!missing) {
        uint8_t *plain = NULL;
        size_t plain_len = 0;
        int rc = android_keystore_call("vaultUnwrap", blob, blob_len,
                                       &plain, &plain_len);
        sodium_memzero(blob, blob_len);
        free(blob);
        if (rc != 0 || !plain || plain_len != VAULT_KEY_LEN) {
            if (plain) {
                sodium_memzero(plain, plain_len);
                free(plain);
            }
            set_error(error, error_size, "Android Keystore could not unwrap vault key");
            return false;
        }
        memcpy(g_vault_master, plain, VAULT_KEY_LEN);
        sodium_memzero(plain, plain_len);
        free(plain);
        return true;
    }
    uint8_t wrapped_plain[VAULT_KEY_LEN];
    if (!new_master_key(wrapped_plain)) {
        set_error(error, error_size, "Secure random generator failed");
        return false;
    }
    uint8_t *wrapped = NULL;
    size_t wrapped_len = 0;
    int rc = android_keystore_call("vaultWrap", wrapped_plain, VAULT_KEY_LEN,
                                   &wrapped, &wrapped_len);
    if (rc != 0 || !wrapped || wrapped_len == 0) {
        sodium_memzero(wrapped_plain, sizeof(wrapped_plain));
        if (wrapped) {
            sodium_memzero(wrapped, wrapped_len);
            free(wrapped);
        }
        set_error(error, error_size, "Android Keystore could not wrap vault key");
        return false;
    }
    bool ok = write_file_atomic(path, wrapped, wrapped_len, true);
    sodium_memzero(wrapped, wrapped_len);
    free(wrapped);
    if (!ok) {
        sodium_memzero(wrapped_plain, sizeof(wrapped_plain));
        set_error(error, error_size, "Could not persist wrapped vault key");
        return false;
    }
    memcpy(g_vault_master, wrapped_plain, VAULT_KEY_LEN);
    sodium_memzero(wrapped_plain, sizeof(wrapped_plain));
    return true;
}

static bool android_wipe_store(void)
{
    uint8_t dummy = 0;
    uint8_t *out = NULL;
    size_t out_len = 0;
    int rc = android_keystore_call("vaultReset", &dummy, 0, &out, &out_len);
    if (out) {
        sodium_memzero(out, out_len);
        free(out);
    }
    return rc == 0;
}
#elif defined(__linux__)
typedef struct SecretSchemaAttribute {
    const char *name;
    int type;
} SecretSchemaAttribute;

typedef struct SecretSchema {
    const char *name;
    int flags;
    SecretSchemaAttribute attributes[32];
} SecretSchema;

typedef struct GErrorStub {
    unsigned int domain;
    int code;
    char *message;
} GErrorStub;

typedef void (*g_error_free_fn)(GErrorStub *);
typedef int (*secret_store_fn)(const SecretSchema *, const char *, const char *,
                               const char *, void *, GErrorStub **, ...);
typedef char *(*secret_lookup_fn)(const SecretSchema *, void *,
                                   GErrorStub **, ...);
typedef int (*secret_clear_fn)(const SecretSchema *, void *, GErrorStub **, ...);
typedef void (*secret_free_fn)(char *);

typedef struct SecretApi {
    void *libsecret;
    void *libglib;
    secret_store_fn store;
    secret_lookup_fn lookup;
    secret_clear_fn clear;
    secret_free_fn secret_free;
    g_error_free_fn error_free;
} SecretApi;

static SecretSchema g_secret_schema = {
    "org.embers.CommunityChat.Vault",
    2, /* SECRET_SCHEMA_DONT_MATCH_NAME */
    { { "vault", 0 } }
};

static SecretApi g_secret_api;
static bool g_secret_api_loaded = false;

static bool secret_api_load(SecretApi *api)
{
    if (g_secret_api_loaded) {
        *api = g_secret_api;
        return true;
    }
    memset(&g_secret_api, 0, sizeof(g_secret_api));
    /* Never dlclose libsecret/libglib: they register GTypes and static
     * interned strings inside GLib that outlive a dlclose() and cause SIGSEGV
     * on subsequent lookups. */
    g_secret_api.libsecret = dlopen("libsecret-1.so.0",
                                    RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
    if (!g_secret_api.libsecret)
        return false;
    g_secret_api.libglib = dlopen("libglib-2.0.so.0",
                                  RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
    g_secret_api.store = (secret_store_fn)dlsym(g_secret_api.libsecret,
                                                "secret_password_store_sync");
    g_secret_api.lookup = (secret_lookup_fn)dlsym(g_secret_api.libsecret,
                                                  "secret_password_lookup_sync");
    g_secret_api.clear = (secret_clear_fn)dlsym(g_secret_api.libsecret,
                                                "secret_password_clear_sync");
    g_secret_api.secret_free = (secret_free_fn)dlsym(g_secret_api.libsecret,
                                                     "secret_password_free");
    if (g_secret_api.libglib)
        g_secret_api.error_free = (g_error_free_fn)dlsym(g_secret_api.libglib,
                                                         "g_error_free");
    if (!g_secret_api.store || !g_secret_api.lookup ||
        !g_secret_api.clear || !g_secret_api.secret_free) {
        memset(&g_secret_api, 0, sizeof(g_secret_api));
        return false;
    }
    g_secret_api_loaded = true;
    *api = g_secret_api;
    return true;
}

static void secret_api_close(SecretApi *api)
{
    /* Intentionally keep libsecret/libglib mapped (see secret_api_load). */
    (void)api;
}

/* Returns 1 if found, 0 if absent, -1 on store/decoding failure. */
static int linux_lookup_master(SecretApi *api, uint8_t out[VAULT_KEY_LEN])
{
    GErrorStub *err = NULL;
    char *secret = api->lookup(&g_secret_schema, NULL, &err,
                               "vault", g_vault_dir, NULL);
    if (err) {
        if (api->error_free)
            api->error_free(err);
        if (secret)
            api->secret_free(secret);
        return -1;
    }
    if (!secret)
        return 0;
    size_t len = strlen(secret);
    size_t bin_len = 0;
    bool ok = len == VAULT_KEY_LEN * 2U &&
              sodium_hex2bin(out, VAULT_KEY_LEN, secret, len, NULL,
                             &bin_len, NULL) == 0 &&
              bin_len == VAULT_KEY_LEN;
    sodium_memzero(secret, len);
    api->secret_free(secret);
    return ok ? 1 : -1;
}

static bool linux_init_master(char *error, size_t error_size)
{
    SecretApi api;
    if (!secret_api_load(&api)) {
        set_error(error, error_size,
                  "Linux Secret Service library (libsecret-1) is unavailable");
        return false;
    }
    int found = linux_lookup_master(&api, g_vault_master);
    if (found < 0) {
        secret_api_close(&api);
        set_error(error, error_size, "Linux Secret Service lookup failed");
        return false;
    }
    if (found > 0) {
        secret_api_close(&api);
        return true;
    }
    /* Fail closed: never mint a replacement master key if encrypted state
     * already exists on disk (that would orphan existing user data). */
    if (existing_encrypted_state_present(g_vault_dir)) {
        secret_api_close(&api);
        set_error(error, error_size,
                  "Vault key missing from Secret Service while encrypted data "
                  "exists; refusing to overwrite existing data");
        return false;
    }
    if (!new_master_key(g_vault_master)) {
        secret_api_close(&api);
        set_error(error, error_size, "Secure random generator failed");
        return false;
    }
    char hex[VAULT_KEY_LEN * 2U + 1U];
    sodium_bin2hex(hex, sizeof(hex), g_vault_master, VAULT_KEY_LEN);
    GErrorStub *err = NULL;
    int stored = api.store(&g_secret_schema, "default",
                           "Ember community chat local vault key",
                           hex, NULL, &err,
                           "vault", g_vault_dir, NULL);
    sodium_memzero(hex, sizeof(hex));
    if (err) {
        if (api.error_free)
            api.error_free(err);
        err = NULL;
    }
    if (!stored) {
        sodium_memzero(g_vault_master, sizeof(g_vault_master));
        secret_api_close(&api);
        set_error(error, error_size,
                  "Linux Secret Service could not persist vault key");
        return false;
    }
    secret_api_close(&api);
    return true;
}

static bool linux_wipe_store(const char *data_dir)
{
    if (!data_dir || !data_dir[0])
        return false;
    SecretApi api;
    if (!secret_api_load(&api))
        return false;
    GErrorStub *err = NULL;
    int ok = api.clear(&g_secret_schema, NULL, &err,
                       "vault", data_dir, NULL);
    if (err) {
        if (api.error_free)
            api.error_free(err);
        ok = 0;
    }
    secret_api_close(&api);
    return ok != 0;
}
#elif defined(_WIN32)
static bool windows_init_master(char *error, size_t error_size)
{
    char path[700];
    if (!path_join(path, sizeof(path), g_vault_dir, "vault.dpapi")) {
        set_error(error, error_size, "Vault path is too long");
        return false;
    }
    DWORD existing_attr = GetFileAttributesA(path);
    if (existing_attr != INVALID_FILE_ATTRIBUTES) {
        if (existing_attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) {
            set_error(error, error_size, "Vault key path is not a regular file");
            return false;
        }
        HANDLE rf = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                                OPEN_EXISTING,
                                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT,
                                NULL);
        if (rf == INVALID_HANDLE_VALUE) {
            set_error(error, error_size, "Could not open wrapped vault key");
            return false;
        }
        uint8_t buf[2048];
        DWORD n = 0;
        BOOL read_ok = ReadFile(rf, buf, sizeof(buf), &n, NULL);
        CloseHandle(rf);
        if (!read_ok || n == 0 || n >= sizeof(buf)) {
            sodium_memzero(buf, sizeof(buf));
            set_error(error, error_size, "Invalid wrapped vault key");
            return false;
        }
        DATA_BLOB in = { n, buf };
        DATA_BLOB out = { 0, NULL };
        BOOL ok = CryptUnprotectData(&in, NULL, NULL, NULL, NULL,
                                     CRYPTPROTECT_UI_FORBIDDEN, &out);
        sodium_memzero(buf, sizeof(buf));
        if (!ok || out.cbData != VAULT_KEY_LEN || !out.pbData) {
            if (out.pbData)
                LocalFree(out.pbData);
            set_error(error, error_size, "Windows DPAPI could not unwrap vault key");
            return false;
        }
        memcpy(g_vault_master, out.pbData, VAULT_KEY_LEN);
        SecureZeroMemory(out.pbData, out.cbData);
        LocalFree(out.pbData);
        return true;
    }
    if (existing_encrypted_state_present(g_vault_dir)) {
        set_error(error, error_size,
                  "Wrapped vault key missing while encrypted data exists; "
                  "refusing to overwrite existing data");
        return false;
    }
    if (!new_master_key(g_vault_master)) {
        set_error(error, error_size, "Secure random generator failed");
        return false;
    }
    DATA_BLOB in = { VAULT_KEY_LEN, g_vault_master };
    DATA_BLOB out = { 0, NULL };
    if (!CryptProtectData(&in, L"AromaCommunity vault", NULL, NULL, NULL,
                          CRYPTPROTECT_UI_FORBIDDEN, &out) || !out.pbData) {
        sodium_memzero(g_vault_master, sizeof(g_vault_master));
        set_error(error, error_size, "Windows DPAPI could not wrap vault key");
        return false;
    }
    uint8_t rnd[8];
    char hex[17];
    randombytes_buf(rnd, sizeof(rnd));
    sodium_bin2hex(hex, sizeof(hex), rnd, sizeof(rnd));
    char tmp_path[760];
    int tn = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%lu.%s",
                      path, (unsigned long)GetCurrentProcessId(), hex);
    bool ok = tn > 0 && (size_t)tn < sizeof(tmp_path);
    if (ok) {
        /* The vault lives under %LOCALAPPDATA%\aroma_community_chat, whose
         * inherited ACL already restricts access to the current user.  An
         * explicit custom SDDL using the OWNER RIGHTS SID rejects access on
         * some Windows/Wine configurations (error 5) and made the encrypted
         * store unavailable, so rely on the parent directory ACL instead. */
        SECURITY_ATTRIBUTES sa;
        memset(&sa, 0, sizeof(sa));
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = FALSE;
        sa.lpSecurityDescriptor = NULL;
        HANDLE h = CreateFileA(tmp_path, GENERIC_WRITE, 0, &sa, CREATE_NEW,
                               FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH |
                                   FILE_FLAG_OPEN_REPARSE_POINT,
                               NULL);
        if (h == INVALID_HANDLE_VALUE) {
            ok = false;
        } else {
            DWORD written = 0;
            ok = WriteFile(h, out.pbData, out.cbData, &written, NULL) &&
                 written == out.cbData && FlushFileBuffers(h);
            if (!CloseHandle(h))
                ok = false;
            if (ok) {
                ok = MoveFileExA(tmp_path, path,
                                 MOVEFILE_REPLACE_EXISTING |
                                     MOVEFILE_WRITE_THROUGH) != 0;
            }
            if (!ok)
                DeleteFileA(tmp_path);
        }
    }
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    if (!ok) {
        sodium_memzero(g_vault_master, sizeof(g_vault_master));
        set_error(error, error_size, "Could not persist wrapped vault key");
        return false;
    }
    return true;
}
#endif

bool vault_init(const char *data_dir, char *error, size_t error_size)
{
    if (error && error_size)
        error[0] = '\0';
    if (!data_dir || !data_dir[0] || strlen(data_dir) >= sizeof(g_vault_dir)) {
        set_error(error, error_size, "Invalid vault data directory");
        return false;
    }
    pthread_mutex_lock(&g_vault_lock);
    if (g_vault_ready && strcmp(g_vault_dir, data_dir) == 0) {
        pthread_mutex_unlock(&g_vault_lock);
        return true;
    }
    if (sodium_init() < 0) {
        pthread_mutex_unlock(&g_vault_lock);
        set_error(error, error_size, "Could not initialise libsodium");
        return false;
    }
    vault_clear_master_locked();
    g_vault_dir[0] = '\0';
    g_vault_ready = false;
    vault_mlock_master_locked();
    snprintf(g_vault_dir, sizeof(g_vault_dir), "%s", data_dir);
    bool ok = false;
#if defined(__ANDROID__)
    ok = android_init_master(error, error_size);
#elif defined(__linux__)
    ok = linux_init_master(error, error_size);
#elif defined(_WIN32)
    ok = windows_init_master(error, error_size);
#else
    set_error(error, error_size, "No supported OS key store for this target");
#endif
    g_vault_ready = ok;
    if (!ok) {
        vault_clear_master_locked();
        g_vault_dir[0] = '\0';
    }
    pthread_mutex_unlock(&g_vault_lock);
    return ok;
}

bool vault_is_ready(void)
{
    pthread_mutex_lock(&g_vault_lock);
    bool ready = g_vault_ready;
    pthread_mutex_unlock(&g_vault_lock);
    return ready;
}

void vault_shutdown(void)
{
    pthread_mutex_lock(&g_vault_lock);
    vault_clear_master_locked();
    g_vault_dir[0] = '\0';
    g_vault_ready = false;
    pthread_mutex_unlock(&g_vault_lock);
}

bool vault_wipe(const char *data_dir)
{
    pthread_mutex_lock(&g_vault_lock);
    char target_dir[512];
    const char *src = data_dir && data_dir[0] ? data_dir : g_vault_dir;
    snprintf(target_dir, sizeof(target_dir), "%s", src);
    vault_clear_master_locked();
    g_vault_dir[0] = '\0';
    g_vault_ready = false;
    pthread_mutex_unlock(&g_vault_lock);

    bool ok = true;
#if defined(__ANDROID__)
    ok = android_wipe_store();
#elif defined(__linux__)
    ok = linux_wipe_store(target_dir);
#elif defined(_WIN32)
    (void)target_dir;
#endif
    char path[700];
    static const char *files[] = { "vault.key", "vault.dpapi", "identity.key" };
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); ++i) {
        if (target_dir[0] && path_join(path, sizeof(path), target_dir, files[i]))
            vault_secure_delete(path);
    }
    return ok;
}

bool vault_encrypt(const uint8_t *plain, size_t plain_len,
                   const uint8_t *aad, size_t aad_len,
                   uint8_t **out, size_t *out_len)
{
    if (!out || !out_len || (!plain && plain_len) || (aad_len && !aad))
        return false;
    *out = NULL;
    *out_len = 0;
    if (plain_len > SIZE_MAX - VAULT_NONCE_LEN - VAULT_TAG_LEN)
        return false;
    size_t total = VAULT_NONCE_LEN + VAULT_TAG_LEN + plain_len;
    uint8_t *buf = malloc(total ? total : 1);
    if (!buf)
        return false;
    randombytes_buf(buf, VAULT_NONCE_LEN);
    unsigned long long ct_len = 0;
    pthread_mutex_lock(&g_vault_lock);
    bool ok = g_vault_ready &&
              crypto_aead_xchacha20poly1305_ietf_encrypt(
                  buf + VAULT_NONCE_LEN, &ct_len,
                  plain, (unsigned long long)plain_len,
                  aad, (unsigned long long)aad_len,
                  NULL, buf, g_vault_master) == 0 &&
              ct_len == (unsigned long long)plain_len + VAULT_TAG_LEN;
    pthread_mutex_unlock(&g_vault_lock);
    if (!ok) {
        sodium_memzero(buf, total);
        free(buf);
        return false;
    }
    *out = buf;
    *out_len = total;
    return true;
}

bool vault_decrypt(const uint8_t *enc, size_t enc_len,
                   const uint8_t *aad, size_t aad_len,
                   uint8_t **out, size_t *out_len)
{
    if (!enc || !out || !out_len || (aad_len && !aad))
        return false;
    *out = NULL;
    *out_len = 0;
    if (enc_len < VAULT_NONCE_LEN + VAULT_TAG_LEN)
        return false;
    size_t ct_len = enc_len - VAULT_NONCE_LEN;
    if (ct_len < VAULT_TAG_LEN)
        return false;
    size_t plain_len = ct_len - VAULT_TAG_LEN;
    uint8_t *buf = malloc(plain_len ? plain_len : 1);
    if (!buf)
        return false;
    unsigned long long got = 0;
    pthread_mutex_lock(&g_vault_lock);
    bool ok = g_vault_ready &&
              crypto_aead_xchacha20poly1305_ietf_decrypt(
                  buf, &got, NULL,
                  enc + VAULT_NONCE_LEN, (unsigned long long)ct_len,
                  aad, (unsigned long long)aad_len,
                  enc, g_vault_master) == 0 &&
              got == (unsigned long long)plain_len;
    pthread_mutex_unlock(&g_vault_lock);
    if (!ok) {
        sodium_memzero(buf, plain_len);
        free(buf);
        return false;
    }
    *out = buf;
    *out_len = plain_len;
    return true;
}

int vault_save_private(const char *data_dir, const char *name,
                       const uint8_t *plain, size_t plain_len,
                       const char *domain)
{
    if (!data_dir || !is_safe_name(name) || !domain || !vault_is_ready() ||
        (!plain && plain_len))
        return -1;
    uint8_t *enc = NULL;
    size_t enc_len = 0;
    if (!vault_encrypt(plain, plain_len, (const uint8_t *)domain,
                       strlen(domain), &enc, &enc_len))
        return -1;
    char path[700];
    if (!path_join(path, sizeof(path), data_dir, name)) {
        sodium_memzero(enc, enc_len);
        free(enc);
        return -1;
    }
    int result = -1;
#if defined(_WIN32)
    FILE *f = fopen(path, "wb");
    bool ok = f && fwrite(enc, 1, enc_len, f) == enc_len && fflush(f) == 0;
    if (f && fclose(f) != 0)
        ok = false;
    result = ok ? 1 : -1;
#else
    result = write_file_atomic(path, enc, enc_len, true) ? 1 : -1;
#endif
    sodium_memzero(enc, enc_len);
    free(enc);
    return result;
}

int vault_load_private(const char *data_dir, const char *name,
                       const char *domain, uint8_t **out, size_t *out_len)
{
    if (out)
        *out = NULL;
    if (out_len)
        *out_len = 0;
    if (!data_dir || !is_safe_name(name) || !domain || !vault_is_ready() ||
        !out || !out_len)
        return -1;
    char path[700];
    if (!path_join(path, sizeof(path), data_dir, name))
        return -1;
    uint8_t *enc = NULL;
    size_t enc_len = 0;
    bool missing = false;
#if defined(_WIN32)
    FILE *f = fopen(path, "rb");
    if (!f) {
        if (errno == ENOENT)
            return 0;
        return -1;
    }
    bool seek_ok = fseek(f, 0, SEEK_END) == 0;
    long sz = seek_ok ? ftell(f) : -1;
    if (!seek_ok || sz <= 0 || (uint64_t)sz > VAULT_MAX_FILE + VAULT_NONCE_LEN +
            VAULT_TAG_LEN || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }
    enc_len = (size_t)sz;
    enc = malloc(enc_len);
    if (!enc || fread(enc, 1, enc_len, f) != enc_len) {
        free(enc);
        fclose(f);
        return -1;
    }
    fclose(f);
#else
    if (!read_file_bounded(path, VAULT_MAX_FILE + VAULT_NONCE_LEN + VAULT_TAG_LEN,
                           &enc, &enc_len, &missing))
        return -1;
    if (missing)
        return 0;
#endif
    uint8_t *plain = NULL;
    size_t plain_len = 0;
    bool ok = vault_decrypt(enc, enc_len, (const uint8_t *)domain,
                            strlen(domain), &plain, &plain_len);
    sodium_memzero(enc, enc_len);
    free(enc);
    if (!ok)
        return -1;
    *out = plain;
    *out_len = plain_len;
    return 1;
}

bool vault_secure_delete(const char *path)
{
    if (!path || !path[0])
        return false;
#if defined(_WIN32)
    FILE *f = fopen(path, "r+b");
    if (f) {
        if (fseek(f, 0, SEEK_END) == 0) {
            long len = ftell(f);
            if (len > 0) {
                rewind(f);
                uint8_t zeros[4096] = {0};
                long left = len;
                while (left > 0) {
                    size_t chunk = (size_t)(left > (long)sizeof(zeros) ? (long)sizeof(zeros) : left);
                    if (fwrite(zeros, 1, chunk, f) != chunk)
                        break;
                    left -= (long)chunk;
                }
                fflush(f);
            }
        }
        fclose(f);
    }
    return DeleteFileA(path) != 0 || GetLastError() == ERROR_FILE_NOT_FOUND;
#else
    struct stat st;
    if (lstat(path, &st) != 0)
        return errno == ENOENT;
    if (!S_ISREG(st.st_mode))
        return unlink(path) == 0;
    int fd = open(path, O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd >= 0) {
        uint8_t zeros[4096];
        memset(zeros, 0, sizeof(zeros));
        uint64_t total = st.st_size > 0 ? (uint64_t)st.st_size : 0;
        uint64_t off = 0;
        while (off < total) {
            size_t chunk = (total - off) > sizeof(zeros)
                               ? sizeof(zeros)
                               : (size_t)(total - off);
            if (!write_all_fd(fd, zeros, chunk))
                break;
            off += chunk;
        }
        fsync(fd);
        close(fd);
    }
    return unlink(path) == 0 || errno == ENOENT;
#endif
}
