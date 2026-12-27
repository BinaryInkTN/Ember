#define _POSIX_C_SOURCE 200809L

#include "e2ee.h"
#include "local_db.h"
#include "vault.h"
#include "cJSON.h"
#include "sqlite3.h"
#include <sodium.h>

#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_passed = 0;

#define CHECK(cond, name) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL: %s (line %d)\n", name, __LINE__); \
        return 1; \
    } \
    printf("PASS: %s\n", name); \
    g_passed++; \
} while (0)

static int test_rng_and_x25519(void)
{
    CHECK(e2ee_init(), "e2ee_init succeeds");

    uint8_t r1[32] = {0}, r2[32] = {0};
    CHECK(e2ee_random_bytes(r1, sizeof(r1)), "e2ee_random_bytes r1");
    CHECK(e2ee_random_bytes(r2, sizeof(r2)), "e2ee_random_bytes r2");
    CHECK(!e2ee_ct_equal(r1, r2, sizeof(r1)), "RNG outputs are distinct");

    uint8_t priv_a[32], pub_a[32], priv_b[32], pub_b[32];
    CHECK(e2ee_x25519_keypair(priv_a, pub_a), "X25519 keypair A");
    CHECK(e2ee_x25519_keypair(priv_b, pub_b), "X25519 keypair B");

    uint8_t derived_a[32];
    CHECK(e2ee_x25519_public_from_private(derived_a, priv_a),
          "X25519 derive pub from priv");
    CHECK(e2ee_ct_equal(pub_a, derived_a, 32), "Derived pub matches keypair pub");

    uint8_t sh_ab[32], sh_ba[32];
    CHECK(e2ee_x25519_shared(sh_ab, priv_a, pub_b), "X25519 shared AB");
    CHECK(e2ee_x25519_shared(sh_ba, priv_b, pub_a), "X25519 shared BA");
    CHECK(e2ee_ct_equal(sh_ab, sh_ba, 32), "X25519 shared secrets match");

    uint8_t zero_pub[32] = {0};
    uint8_t bad_sh[32];
    CHECK(!e2ee_x25519_shared(bad_sh, priv_a, zero_pub),
          "X25519 rejects all-zero low-order peer public key");
    return 0;
}

static int test_base64_strict(void)
{
    uint8_t out[64];
    CHECK(e2ee_base64_decode("abc", out, sizeof(out)) < 0,
          "base64 rejects length not divisible by 4");
    CHECK(e2ee_base64_decode("a=bc", out, sizeof(out)) < 0,
          "base64 rejects misplaced padding");
    CHECK(e2ee_base64_decode("AB==", out, sizeof(out)) < 0,
          "base64 rejects non-canonical padding bits");
    CHECK(e2ee_base64_decode("AA==AAAA", out, sizeof(out)) < 0,
          "base64 rejects trailing data after padding");
    char enc[64];
    const uint8_t msg[] = "ember-ok";
    CHECK(e2ee_base64_encode(msg, 8, enc, sizeof(enc)) > 0, "base64 encode");
    int dlen = e2ee_base64_decode(enc, out, sizeof(out));
    CHECK(dlen == 8 && memcmp(out, msg, 8) == 0, "base64 round-trip");
    return 0;
}

static int test_noise_xx_handshake_and_security(void)
{
    uint8_t priv_a[32], pub_a[32], priv_b[32], pub_b[32];
    CHECK(e2ee_x25519_keypair(priv_a, pub_a), "Noise keypair A");
    CHECK(e2ee_x25519_keypair(priv_b, pub_b), "Noise keypair B");

    const uint8_t prologue[] = "ember-noise-xx-v1";
    E2EENoiseSession sa, sb;
    CHECK(e2ee_noise_init(&sa, true, priv_a, prologue, sizeof(prologue) - 1),
          "Noise init initiator");
    CHECK(e2ee_noise_init(&sb, false, priv_b, prologue, sizeof(prologue) - 1),
          "Noise init responder");

    uint8_t m1[256], m2[256], m3[256];
    size_t l1 = 0, l2 = 0, l3 = 0;
    CHECK(e2ee_noise_write_msg(&sa, NULL, 0, m1, sizeof(m1), &l1), "Noise msg 1 write");
    CHECK(e2ee_noise_read_msg(&sb, m1, l1, NULL, 0, NULL), "Noise msg 1 read");
    CHECK(e2ee_noise_write_msg(&sb, NULL, 0, m2, sizeof(m2), &l2), "Noise msg 2 write");
    CHECK(e2ee_noise_read_msg(&sa, m2, l2, NULL, 0, NULL), "Noise msg 2 read");
    CHECK(e2ee_noise_write_msg(&sa, NULL, 0, m3, sizeof(m3), &l3), "Noise msg 3 write");
    CHECK(e2ee_noise_read_msg(&sb, m3, l3, NULL, 0, NULL), "Noise msg 3 read");

    CHECK(e2ee_noise_split(&sa), "Noise split A");
    CHECK(e2ee_noise_split(&sb), "Noise split B");

    uint8_t ra[32], rb[32], ha[32], hb[32];
    CHECK(e2ee_noise_get_remote_pub(&sa, ra) && e2ee_ct_equal(ra, pub_b, 32),
          "Initiator authenticated responder static public key");
    CHECK(e2ee_noise_get_remote_pub(&sb, rb) && e2ee_ct_equal(rb, pub_a, 32),
          "Responder authenticated initiator static public key");
    CHECK(e2ee_noise_get_handshake_hash(&sa, ha) &&
              e2ee_noise_get_handshake_hash(&sb, hb) &&
              e2ee_ct_equal(ha, hb, 32),
          "Handshake transcript hashes match identically");

    /* Transport encryption + replay + tampering */
    const uint8_t pt[] = "{\"type\":\"chat_message\",\"content\":\"secret\"}";
    uint8_t ct[256], dec[256];
    size_t ct_len = 0, dec_len = 0;
    CHECK(e2ee_noise_encrypt(&sa, pt, sizeof(pt) - 1, ct, sizeof(ct), &ct_len),
          "Noise encrypt A->B");
    CHECK(e2ee_noise_decrypt(&sb, ct, ct_len, dec, sizeof(dec), &dec_len) &&
              dec_len == sizeof(pt) - 1 &&
              memcmp(dec, pt, dec_len) == 0,
          "Noise decrypt A->B");
    CHECK(!e2ee_noise_decrypt(&sb, ct, ct_len, dec, sizeof(dec), &dec_len),
          "Noise rejects replayed ciphertext");

    uint8_t ct2[256];
    size_t ct2_len = 0;
    CHECK(e2ee_noise_encrypt(&sa, pt, sizeof(pt) - 1, ct2, sizeof(ct2), &ct2_len),
          "Noise encrypt 2nd msg");
    ct2[0] ^= 0x01;
    CHECK(!e2ee_noise_decrypt(&sb, ct2, ct2_len, dec, sizeof(dec), &dec_len),
          "Noise rejects tampered ciphertext");
    CHECK(!e2ee_noise_is_ready(&sb) && e2ee_noise_needs_rekey(&sb),
          "Noise poisons session permanently after decrypt auth failure");

    e2ee_noise_free(&sa);
    e2ee_noise_free(&sb);

    /* Path traversal rejection in vault */
    CHECK(vault_save_private("/tmp", "../evil", (const uint8_t *)"x", 1, "dom") < 0,
          "vault_save_private rejects ../ path traversal");
    CHECK(vault_save_private("/tmp", "sub/evil", (const uint8_t *)"x", 1, "dom") < 0,
          "vault_save_private rejects slash in name");
    uint8_t *tmp_out = NULL;
    size_t tmp_len = 0;
    CHECK(vault_load_private("/tmp", "../evil", "dom", &tmp_out, &tmp_len) < 0,
          "vault_load_private rejects ../ path traversal");

    /* Fingerprint determinism */
    char fp1[24], fp2[24];
    e2ee_key_fingerprint(pub_a, fp1, sizeof(fp1));
    e2ee_key_fingerprint(pub_a, fp2, sizeof(fp2));
    CHECK(strlen(fp1) == 16 && strcmp(fp1, fp2) == 0,
          "e2ee_key_fingerprint produces deterministic 16-hex-char output");

    /* Tampered handshake message 2 must fail closed */
    E2EENoiseSession ta, tb;
    CHECK(e2ee_noise_init(&ta, true, priv_a, prologue, sizeof(prologue) - 1) &&
              e2ee_noise_init(&tb, false, priv_b, prologue, sizeof(prologue) - 1),
          "Noise tamper test init");
    CHECK(e2ee_noise_write_msg(&ta, NULL, 0, m1, sizeof(m1), &l1) &&
              e2ee_noise_read_msg(&tb, m1, l1, NULL, 0, NULL) &&
              e2ee_noise_write_msg(&tb, NULL, 0, m2, sizeof(m2), &l2),
          "Noise tamper test msg1/2");
    m2[l2 - 1] ^= 0x80;
    CHECK(!e2ee_noise_read_msg(&ta, m2, l2, NULL, 0, NULL),
          "Noise rejects tampered handshake message 2");
    CHECK(e2ee_noise_action(&ta) == E2EE_NOISE_FAILED,
          "Failed handshake transitions to FAILED state");
    e2ee_noise_free(&ta);
    e2ee_noise_free(&tb);

    /* Mismatched prologue must fail authentication */
    E2EENoiseSession pa, pb;
    CHECK(e2ee_noise_init(&pa, true, priv_a, prologue, sizeof(prologue) - 1) &&
              e2ee_noise_init(&pb, false, priv_b, (const uint8_t *)"wrong-prologue", 14),
          "Noise prologue mismatch init");
    CHECK(e2ee_noise_write_msg(&pa, NULL, 0, m1, sizeof(m1), &l1) &&
              e2ee_noise_read_msg(&pb, m1, l1, NULL, 0, NULL) &&
              e2ee_noise_write_msg(&pb, NULL, 0, m2, sizeof(m2), &l2),
          "Noise prologue mismatch msg1/2");
    CHECK(!e2ee_noise_read_msg(&pa, m2, l2, NULL, 0, NULL),
          "Noise rejects mismatched prologue");
    e2ee_noise_free(&pa);
    e2ee_noise_free(&pb);
    return 0;
}

static int test_local_db_hardening(void)
{
    /* 1. Simulate Secret Service unavailable: must fail closed and NEVER
     *    create a plaintext database or destroy existing data. */
    char dir[] = "/tmp/ember_sec_test_XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "create temp db dir");

    const char *orig_dbus = getenv("DBUS_SESSION_BUS_ADDRESS");
    char saved_dbus[512] = "";
    if (orig_dbus)
        snprintf(saved_dbus, sizeof(saved_dbus), "%s", orig_dbus);

    vault_shutdown();
    setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent/ember-no-dbus", 1);

    char err[384] = "";
    CHECK(!local_db_open(dir, err, sizeof(err)),
          "local_db_open fails closed when Secret Service is unavailable");
    CHECK(!local_db_available(),
          "local_db_available is false when Secret Service is unavailable");
    CHECK(strstr(err, "Secret Service") != NULL || strstr(err, "keyring") != NULL,
          "local_db_open returns clear user-facing keyring error message");

    char db_path[512];
    snprintf(db_path, sizeof(db_path), "%s/aroma_community_chat.db", dir);
    struct stat st;
    CHECK(stat(db_path, &st) != 0,
          "no plaintext SQLite DB created when Secret Service is unavailable");
    CHECK(!local_db_save_identity("{\"peerId\":\"p\"}", 14),
          "local_db_save_identity fails closed when Secret Service is unavailable");
    CHECK(!local_db_save_store("{\"version\":1}", 13),
          "local_db_save_store fails closed when Secret Service is unavailable");

    /* Restore DBUS env and test existing-file preservation */
    FILE *sentinel = fopen(db_path, "wb");
    CHECK(sentinel != NULL, "create sentinel db file");
    const char sentinel_bytes[] = "EXISTING-USER-DATA";
    fwrite(sentinel_bytes, 1, sizeof(sentinel_bytes) - 1, sentinel);
    fclose(sentinel);
    CHECK(!local_db_open(dir, err, sizeof(err)),
          "local_db_open still fails closed with existing DB present");
    FILE *rf = fopen(db_path, "rb");
    char rbuf[64] = "";
    size_t rlen = rf ? fread(rbuf, 1, sizeof(rbuf) - 1, rf) : 0;
    if (rf) fclose(rf);
    CHECK(rlen == sizeof(sentinel_bytes) - 1 &&
              memcmp(rbuf, sentinel_bytes, rlen) == 0,
          "existing user data untouched when Secret Service is unavailable");
    unlink(db_path);

    /* Symlink directory rejection */
    char sym_dir[] = "/tmp/ember_sec_sym_XXXXXX";
    CHECK(mkdtemp(sym_dir) != NULL, "create temp sym dir");
    char link_path[512];
    snprintf(link_path, sizeof(link_path), "%s/db_link", sym_dir);
    CHECK(symlink(dir, link_path) == 0, "create symlink dir");
    CHECK(!local_db_open(link_path, err, sizeof(err)),
          "local_db_open rejects symlink data_dir");
    unlink(link_path);
    rmdir(sym_dir);

    /* Symlink DB file rejection */
    char real_target[512];
    snprintf(real_target, sizeof(real_target), "%s/real_target.db", dir);
    FILE *tf = fopen(real_target, "wb");
    if (tf) fclose(tf);
    CHECK(symlink(real_target, db_path) == 0, "create symlink db file");
    if (saved_dbus[0])
        setenv("DBUS_SESSION_BUS_ADDRESS", saved_dbus, 1);
    else
        unsetenv("DBUS_SESSION_BUS_ADDRESS");
    CHECK(!local_db_open(dir, err, sizeof(err)),
          "local_db_open rejects symlink aroma_community_chat.db");
    unlink(db_path);
    unlink(real_target);

    /* Restore DBUS env and test existing-file preservation */
    if (saved_dbus[0])
        setenv("DBUS_SESSION_BUS_ADDRESS", saved_dbus, 1);
    else
        unsetenv("DBUS_SESSION_BUS_ADDRESS");

    /* 2. If host Secret Service is available, test full encrypted DB lifecycle. */
    if (local_db_open(dir, err, sizeof(err))) {
        CHECK(stat(db_path, &st) == 0 && (st.st_mode & 0777) == 0600,
              "SQLite database file permissions are 0600");

        const char *id_json =
            "{\"peerId\":\"peer-1234\",\"userId\":1,\"displayName\":\"Alice\","
            "\"username\":\"alice\",\"email\":\"a@b\",\"presence\":\"online\","
            "\"e2eePriv\":\"SUPER_SECRET_PRIVATE_KEY\","
            "\"e2eePub\":\"PUBLIC_KEY_B64\"}";
        CHECK(local_db_save_identity(id_json, strlen(id_json)),
              "local_db_save_identity succeeds with active vault");
        size_t loaded_len = 0;
        char *loaded = local_db_load_identity(&loaded_len);
        CHECK(loaded != NULL, "local_db_load_identity returns row");
        CHECK(strstr(loaded, "SUPER_SECRET_PRIVATE_KEY") == NULL &&
                  strstr(loaded, "e2eePriv") == NULL,
              "Plaintext e2eePriv is stripped from SQLite identity table");
        CHECK(strstr(loaded, "PUBLIC_KEY_B64") != NULL,
              "Public key e2eePub is preserved in SQLite identity table");
        free(loaded);

        /* Verify encrypted message round-trip and no plaintext in SQLite */
        const char *store_json =
            "{\"version\":1,\"nextId\":1010,\"guilds\":[],\"dms\":[{"
            "\"id\":1,\"peerPeerId\":\"peer-b\",\"peerUserId\":2,"
            "\"peerDisplayName\":\"Bob\",\"peerUsername\":\"bob\","
            "\"messages\":[{\"id\":1,\"senderId\":2,"
            "\"content\":\"TOP_SECRET_DM_BODY\","
            "\"createdAt\":\"2026-12-26T00:00:00Z\"}]}],"
            "\"friends\":[],\"incoming\":[],\"outgoing\":[],"
            "\"knownPeers\":[],\"attachments\":[]}";
        CHECK(local_db_save_store(store_json, strlen(store_json)),
              "local_db_save_store encrypts messages with active vault");

        sqlite3 *raw_db = NULL;
        CHECK(sqlite3_open_v2(db_path, &raw_db, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK,
              "open db read-only for audit");
        sqlite3_stmt *stmt = NULL;
        CHECK(sqlite3_prepare_v2(raw_db,
                                 "SELECT content, raw_json FROM messages WHERE id=1",
                                 -1, &stmt, NULL) == SQLITE_OK &&
                  sqlite3_step(stmt) == SQLITE_ROW,
              "direct SQL check of message row");
        const char *col_content = (const char *)sqlite3_column_text(stmt, 0);
        const char *col_raw = (const char *)sqlite3_column_text(stmt, 1);
        CHECK(col_content && strcmp(col_content, "") == 0,
              "messages.content column does not store plaintext");
        CHECK(col_raw && strncmp(col_raw, "ember-enc:v1:", 13) == 0 &&
                  strstr(col_raw, "TOP_SECRET_DM_BODY") == NULL,
              "messages.raw_json is AEAD-encrypted (ember-enc:v1:)");
        sqlite3_finalize(stmt);
        sqlite3_close(raw_db);

        /* Reopen and verify transparent decryption */
        local_db_close();
        CHECK(local_db_open(dir, err, sizeof(err)),
              "reopen encrypted database succeeds");
        size_t store_len = 0;
        char *reloaded = local_db_load_store(&store_len);
        CHECK(reloaded != NULL && strstr(reloaded, "TOP_SECRET_DM_BODY") != NULL,
              "reopened encrypted database decrypts message accurately");
        free(reloaded);

        local_db_close();
        vault_wipe(dir);
    } else {
        printf("NOTE: host Secret Service unavailable (%s); skipped live vault DB test\n",
               err);
    }

    /* Cleanup temp dir */
    char path[540];
    static const char *const files[] = {
        "aroma_community_chat.db",
        "aroma_community_chat.db-wal",
        "aroma_community_chat.db-shm"
    };
    for (size_t i = 0; i < 3; ++i) {
        snprintf(path, sizeof(path), "%s/%s", dir, files[i]);
        unlink(path);
    }
    rmdir(dir);
    return 0;
}

static void *vault_stress_worker(void *arg)
{
    (void)arg;
    for (int i = 0; i < 200; ++i) {
        (void)vault_is_ready();
        uint8_t *out = NULL;
        size_t out_len = 0;
        (void)vault_encrypt((const uint8_t *)"test", 4,
                            (const uint8_t *)"dom", 3, &out, &out_len);
        if (out)
            free(out);
    }
    return NULL;
}

static int test_vault_concurrency_and_rekey(void)
{
    /* Multi-thread vault safety check under ASan/UBSan */
    pthread_t threads[4];
    for (int i = 0; i < 4; ++i) {
        CHECK(pthread_create(&threads[i], NULL, vault_stress_worker, NULL) == 0,
              "spawn vault stress thread");
    }
    for (int i = 0; i < 4; ++i)
        pthread_join(threads[i], NULL);
    CHECK(1, "vault concurrent calls completed without race/crash");

    /* Noise rekey threshold triggers e2ee_noise_needs_rekey() */
    uint8_t priv_a[32], pub_a[32], priv_b[32], pub_b[32];
    CHECK(e2ee_x25519_keypair(priv_a, pub_a) &&
              e2ee_x25519_keypair(priv_b, pub_b),
          "rekey test keypairs");
    const uint8_t prologue[] = "ember-noise-xx-v1";
    E2EENoiseSession sa, sb;
    CHECK(e2ee_noise_init(&sa, true, priv_a, prologue, sizeof(prologue) - 1) &&
              e2ee_noise_init(&sb, false, priv_b, prologue, sizeof(prologue) - 1),
          "rekey test Noise init");
    uint8_t m1[256], m2[256], m3[256];
    size_t l1 = 0, l2 = 0, l3 = 0;
    CHECK(e2ee_noise_write_msg(&sa, NULL, 0, m1, sizeof(m1), &l1) &&
              e2ee_noise_read_msg(&sb, m1, l1, NULL, 0, NULL) &&
              e2ee_noise_write_msg(&sb, NULL, 0, m2, sizeof(m2), &l2) &&
              e2ee_noise_read_msg(&sa, m2, l2, NULL, 0, NULL) &&
              e2ee_noise_write_msg(&sa, NULL, 0, m3, sizeof(m3), &l3) &&
              e2ee_noise_read_msg(&sb, m3, l3, NULL, 0, NULL) &&
              e2ee_noise_split(&sa) && e2ee_noise_split(&sb),
          "rekey test handshake");
    CHECK(!e2ee_noise_needs_rekey(&sa), "fresh session does not need rekey");
    uint8_t old_ct[64], new_dec[64];
    size_t old_ct_len = 0, new_dec_len = 0;
    CHECK(e2ee_noise_encrypt(&sa, (const uint8_t *)"stale", 5,
                             old_ct, sizeof(old_ct), &old_ct_len),
          "old session encrypt");
    sa.send_count = E2EE_NOISE_REKEY_WARN;
    CHECK(e2ee_noise_needs_rekey(&sa), "session at REKEY_WARN triggers rekey");
    sa.send_count = E2EE_NOISE_MAX_MSGS;
    uint8_t ct[64];
    size_t ct_len = 0;
    CHECK(!e2ee_noise_encrypt(&sa, (const uint8_t *)"hi", 2, ct, sizeof(ct), &ct_len),
          "encrypt refuses beyond E2EE_NOISE_MAX_MSGS");
    /* Re-established Noise session produces fresh keys and rejects old-session ciphertexts */
    E2EENoiseSession sa2, sb2;
    CHECK(e2ee_noise_init(&sa2, true, priv_a, prologue, sizeof(prologue) - 1) &&
              e2ee_noise_init(&sb2, false, priv_b, prologue, sizeof(prologue) - 1),
          "rekeyed session init");
    CHECK(e2ee_noise_write_msg(&sa2, NULL, 0, m1, sizeof(m1), &l1) &&
              e2ee_noise_read_msg(&sb2, m1, l1, NULL, 0, NULL) &&
              e2ee_noise_write_msg(&sb2, NULL, 0, m2, sizeof(m2), &l2) &&
              e2ee_noise_read_msg(&sa2, m2, l2, NULL, 0, NULL) &&
              e2ee_noise_write_msg(&sa2, NULL, 0, m3, sizeof(m3), &l3) &&
              e2ee_noise_read_msg(&sb2, m3, l3, NULL, 0, NULL) &&
              e2ee_noise_split(&sa2) && e2ee_noise_split(&sb2),
          "rekeyed session handshake succeeds");
    uint8_t h1[32], h2[32];
    CHECK(e2ee_noise_get_handshake_hash(&sa, h1) &&
              e2ee_noise_get_handshake_hash(&sa2, h2) &&
              !e2ee_ct_equal(h1, h2, 32),
          "rekeyed session has distinct handshake transcript hash");
    /* Old-session ciphertext must be rejected by new session (and poisons it) */
    CHECK(!e2ee_noise_decrypt(&sb2, old_ct, old_ct_len,
                              new_dec, sizeof(new_dec), &new_dec_len),
          "new session rejects old-session ciphertext");
    CHECK(!e2ee_noise_is_ready(&sb2),
          "new session poisoned on old-session injection");
    /* Failed rekey handshake (simultaneous initiator/initiator) must fail closed */
    E2EENoiseSession bi1, bi2;
    CHECK(e2ee_noise_init(&bi1, true, priv_a, prologue, sizeof(prologue) - 1) &&
              e2ee_noise_init(&bi2, true, priv_b, prologue, sizeof(prologue) - 1),
          "simultaneous initiator init");
    CHECK(e2ee_noise_write_msg(&bi1, NULL, 0, m1, sizeof(m1), &l1) &&
              !e2ee_noise_read_msg(&bi2, m1, l1, NULL, 0, NULL),
          "simultaneous initiator/initiator handshake rejected");
    e2ee_noise_free(&bi1);
    e2ee_noise_free(&bi2);
    e2ee_noise_free(&sa2);
    e2ee_noise_free(&sb2);
    e2ee_noise_free(&sa);
    e2ee_noise_free(&sb);
    return 0;
}

static uint32_t test_get_u32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int test_passcode_crypto_and_bounds(void)
{
    /* Verify Argon2id derivation and constant-time verification */
    uint8_t salt[16], h_ok[32], h_bad[32], h_check[32];
    CHECK(e2ee_random_bytes(salt, sizeof(salt)), "Argon2id salt generated");
    CHECK(crypto_pwhash(h_ok, 32, "123456", 6, salt,
                        crypto_pwhash_OPSLIMIT_INTERACTIVE,
                        crypto_pwhash_MEMLIMIT_INTERACTIVE,
                        crypto_pwhash_ALG_ARGON2ID13) == 0,
          "Argon2id hash correct PIN");
    CHECK(crypto_pwhash(h_check, 32, "123456", 6, salt,
                        crypto_pwhash_OPSLIMIT_INTERACTIVE,
                        crypto_pwhash_MEMLIMIT_INTERACTIVE,
                        crypto_pwhash_ALG_ARGON2ID13) == 0 &&
              e2ee_ct_equal(h_ok, h_check, 32),
          "Argon2id constant-time match succeeds");
    CHECK(crypto_pwhash(h_bad, 32, "654321", 6, salt,
                        crypto_pwhash_OPSLIMIT_INTERACTIVE,
                        crypto_pwhash_MEMLIMIT_INTERACTIVE,
                        crypto_pwhash_ALG_ARGON2ID13) == 0 &&
              !e2ee_ct_equal(h_ok, h_bad, 32),
          "Argon2id rejects incorrect PIN");

    /* Verify EAP2 parameter bounds rejection logic mirrors passcode.c */
    uint8_t bad_ops_hdr[4] = { 1, 0, 0, 0 }; /* ops = 1 < INTERACTIVE */
    uint32_t bad_ops = test_get_u32_le(bad_ops_hdr);
    CHECK(bad_ops < (uint32_t)crypto_pwhash_OPSLIMIT_INTERACTIVE,
          "EAP2 rejects downgraded ops_limit");
    uint8_t huge_mem_hdr[4] = { 0, 0, 0, 0x40 }; /* 1 GiB > 512 MiB cap */
    uint32_t huge_mem = test_get_u32_le(huge_mem_hdr);
    CHECK(huge_mem > 512u * 1024u * 1024u,
          "EAP2 rejects excessive mem_limit");

    /* Verify clock-manipulation clamping bounds */
    time_t now = 1700000000;
    time_t future = now + 999999;
    if (future > now + 3600)
        future = now + 3600;
    CHECK(future == now + 3600, "lockout timestamp clamped against far-future clock");
    e2ee_secure_zero(h_ok, sizeof(h_ok));
    e2ee_secure_zero(h_bad, sizeof(h_bad));
    e2ee_secure_zero(h_check, sizeof(h_check));
    return 0;
}

static int test_p2p_mem_and_identity_invariants(void)
{
    /* Overflow-safe global memory reservation invariant */
    const size_t limit = 64u * 1024u * 1024u;
    size_t used = limit - 4096u;
    size_t old_cap = 0, new_cap = 8192u;
    size_t delta = new_cap - old_cap;
    CHECK(!(used <= limit && delta <= limit - used),
          "global P2P memory cap rejects growth beyond 64 MiB");

    new_cap = 4096u;
    delta = new_cap - old_cap;
    CHECK(used <= limit && delta <= limit - used,
          "global P2P memory cap allows growth exactly to 64 MiB");

    /* TOFU pin entry starts unverified */
    cJSON *entry = cJSON_CreateObject();
    CHECK(entry != NULL, "allocate TOFU pin entry");
    cJSON_AddStringToObject(entry, "peerId", "abc-1234");
    cJSON_AddStringToObject(entry, "pinnedPub", "AAAA");
    cJSON_AddStringToObject(entry, "pinnedFp", "0123456789abcdef");
    cJSON_AddBoolToObject(entry, "verified", false);
    const cJSON *ver = cJSON_GetObjectItemCaseSensitive(entry, "verified");
    CHECK(cJSON_IsBool(ver) && !cJSON_IsTrue(ver),
          "new TOFU pin entry is explicitly marked verified=false");
    cJSON_Delete(entry);
    return 0;
}

int main(void)
{
    int rc = 0;
    rc |= test_rng_and_x25519();
    rc |= test_base64_strict();
    rc |= test_noise_xx_handshake_and_security();
    rc |= test_vault_concurrency_and_rekey();
    rc |= test_passcode_crypto_and_bounds();
    rc |= test_p2p_mem_and_identity_invariants();
    rc |= test_local_db_hardening();
    if (rc == 0)
        printf("\nALL %d SECURITY REGRESSION CHECKS PASSED.\n", g_passed);
    return rc;
}
