#include "local_db.h"

#include "cJSON.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__EMSCRIPTEN__)

bool local_db_open(const char *data_dir, char *error, size_t error_size)
{
    (void)data_dir;
    if (error && error_size > 0)
        error[0] = '\0';
    return false;
}

void local_db_close(void) {}

bool local_db_available(void)
{
    return false;
}

char *local_db_load_identity(size_t *out_len)
{
    if (out_len)
        *out_len = 0;
    return NULL;
}

char *local_db_load_store(size_t *out_len)
{
    if (out_len)
        *out_len = 0;
    return NULL;
}

bool local_db_save_identity(const char *json, size_t len)
{
    (void)json;
    (void)len;
    return false;
}

bool local_db_save_store(const char *json, size_t len)
{
    (void)json;
    (void)len;
    return false;
}

#else

#include "sqlite3.h"
#include <pthread.h>


static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

static sqlite3 *g_db = NULL;
static char g_db_path[640];

static bool g_read_failed;
static bool g_bad_row;


typedef struct { int chat, direct, id; uint64_t hash; } Row;
typedef struct { Row *v; size_t len, cap; bool valid; } Rows;
static Rows g_saved;

static void rows_free(Rows *r)
{
    free(r->v);
    memset(r, 0, sizeof(*r));
}

static const char *const k_schema =
    "CREATE TABLE IF NOT EXISTS meta ("
    "  key TEXT PRIMARY KEY,"
    "  value TEXT NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS identity ("
    "  id INTEGER PRIMARY KEY CHECK (id = 1),"
    "  peer_id TEXT NOT NULL,"
    "  user_id INTEGER NOT NULL,"
    "  display_name TEXT NOT NULL,"
    "  username TEXT NOT NULL,"
    "  email TEXT NOT NULL,"
    "  about TEXT NOT NULL DEFAULT '',"
    "  accent_color TEXT NOT NULL DEFAULT '#D0BCFF',"
    "  presence TEXT NOT NULL,"
    "  notifications_enabled INTEGER NOT NULL DEFAULT 1,"
    "  friend_token TEXT NOT NULL DEFAULT '',"
    "  raw_json TEXT NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS guilds ("
    "  id INTEGER PRIMARY KEY,"
    "  name TEXT NOT NULL,"
    "  description TEXT,"
    "  icon_color TEXT,"
    "  permissions INTEGER,"
    "  discoverable INTEGER,"
    "  owner INTEGER,"
    "  raw_json TEXT NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS channels ("
    "  id INTEGER PRIMARY KEY,"
    "  guild_id INTEGER NOT NULL,"
    "  name TEXT NOT NULL,"
    "  topic TEXT,"
    "  kind TEXT,"
    "  category TEXT,"
    "  position INTEGER,"
    "  last_read_message_id INTEGER,"
    "  raw_json TEXT NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS dms ("
    "  id INTEGER PRIMARY KEY,"
    "  peer_peer_id TEXT,"
    "  peer_user_id INTEGER,"
    "  peer_display_name TEXT,"
    "  peer_username TEXT,"
    "  last_read_message_id INTEGER,"
    "  peer_last_read_message_id INTEGER,"
    "  raw_json TEXT NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS messages ("
    "  id INTEGER NOT NULL,"
    "  channel_id INTEGER NOT NULL,"
    "  direct INTEGER NOT NULL DEFAULT 0,"
    "  guild_id INTEGER,"
    "  sender_id INTEGER,"
    "  content TEXT,"
    "  created_at TEXT,"
    "  reply_to_id INTEGER,"
    "  raw_json TEXT NOT NULL,"
    "  PRIMARY KEY (channel_id, direct, id)"
    ");"
    "CREATE INDEX IF NOT EXISTS idx_messages_channel"
    "  ON messages(channel_id, direct, created_at, id);"
    "CREATE TABLE IF NOT EXISTS friends ("
    "  user_id INTEGER PRIMARY KEY,"
    "  peer_id TEXT,"
    "  display_name TEXT,"
    "  username TEXT,"
    "  presence TEXT,"
    "  raw_json TEXT NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS friend_requests ("
    "  id INTEGER NOT NULL,"
    "  direction TEXT NOT NULL,"
    "  user_id INTEGER,"
    "  peer_id TEXT,"
    "  display_name TEXT,"
    "  username TEXT,"
    "  created_at TEXT,"
    "  raw_json TEXT NOT NULL,"
    "  PRIMARY KEY (direction, id)"
    ");"
    "CREATE TABLE IF NOT EXISTS known_peers ("
    "  peer_id TEXT PRIMARY KEY,"
    "  user_id INTEGER,"
    "  display_name TEXT,"
    "  username TEXT,"
    "  email TEXT,"
    "  presence TEXT,"
    "  host TEXT,"
    "  port INTEGER,"
    "  raw_json TEXT NOT NULL"
    ");"
    "CREATE TABLE IF NOT EXISTS attachments ("
    "  id INTEGER PRIMARY KEY,"
    "  filename TEXT,"
    "  stored_name TEXT,"
    "  content_type TEXT,"
    "  size INTEGER,"
    "  raw_json TEXT NOT NULL"
    ");";

static void set_error(char *error, size_t error_size, const char *message)
{
    if (!error || error_size == 0)
        return;
    snprintf(error, error_size, "%s", message ? message : "");
}

static const char *jstr_l(const cJSON *obj, const char *key,
                          const char *def)
{
    const cJSON *item =
        obj ? cJSON_GetObjectItemCaseSensitive(obj, key) : NULL;
    return cJSON_IsString(item) && item->valuestring ? item->valuestring : def;
}

static int jint_l(const cJSON *obj, const char *key, int def)
{
    const cJSON *item =
        obj ? cJSON_GetObjectItemCaseSensitive(obj, key) : NULL;
    if (!cJSON_IsNumber(item))
        return def;
    return item->valueint;
}

static bool jbool_l(const cJSON *obj, const char *key, bool def)
{
    const cJSON *item =
        obj ? cJSON_GetObjectItemCaseSensitive(obj, key) : NULL;
    if (!cJSON_IsBool(item))
        return def;
    return cJSON_IsTrue(item);
}

static bool exec_sql(const char *sql)
{
    if (!g_db)
        return false;
    char *error = NULL;
    int rc = sqlite3_exec(g_db, sql, NULL, NULL, &error);
    if (error)
        sqlite3_free(error);
    return rc == SQLITE_OK;
}

static sqlite3_stmt *prepare_sql(const char *sql)
{
    if (!g_db)
        return NULL;
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(g_db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        if (stmt)
            sqlite3_finalize(stmt);
        return NULL;
    }
    return stmt;
}

static bool bind_text(sqlite3_stmt *stmt, int index, const char *value)
{
    return sqlite3_bind_text(stmt, index, value ? value : "", -1,
                             SQLITE_TRANSIENT) == SQLITE_OK;
}

static bool bind_int(sqlite3_stmt *stmt, int index, int value)
{
    return sqlite3_bind_int(stmt, index, value) == SQLITE_OK;
}

static bool bind_int64(sqlite3_stmt *stmt, int index, sqlite3_int64 value)
{
    return sqlite3_bind_int64(stmt, index, value) == SQLITE_OK;
}

static bool step_done(sqlite3_stmt *stmt)
{
    return stmt && sqlite3_step(stmt) == SQLITE_DONE;
}

static void reset_stmt(sqlite3_stmt *stmt)
{
    if (!stmt)
        return;
    sqlite3_reset(stmt);
    sqlite3_clear_bindings(stmt);
}

static cJSON *duplicate_without(const cJSON *obj, const char *key)
{
    cJSON *copy = cJSON_Duplicate(obj, true);
    if (copy && key)
        cJSON_DeleteItemFromObjectCaseSensitive(copy, key);
    return copy;
}

static char *print_unformatted(const cJSON *obj)
{
    if (!obj)
        return NULL;
    return cJSON_PrintUnformatted(obj);
}

static cJSON *parse_text_column(sqlite3_stmt *stmt, int column)
{
    const unsigned char *text = sqlite3_column_text(stmt, column);
    cJSON *item = text ? cJSON_Parse((const char *)text) : NULL;
    if (!item)
        g_bad_row = true;
    return item;
}

static bool next_row(sqlite3_stmt *stmt)
{
    int rc = sqlite3_step(stmt);
    if (rc != SQLITE_ROW && rc != SQLITE_DONE)
        g_read_failed = true;
    return rc == SQLITE_ROW;
}


static bool backup_damaged(void)
{
    char path[700];
    snprintf(path, sizeof(path), "%s.damaged", g_db_path);
    sqlite3 *copy = NULL;
    bool ok = false;
    if (sqlite3_open(path, &copy) == SQLITE_OK) {
        sqlite3_backup *b = sqlite3_backup_init(copy, "main", g_db, "main");
        if (b) {
            ok = sqlite3_backup_step(b, -1) == SQLITE_DONE;
            ok = sqlite3_backup_finish(b) == SQLITE_OK && ok;
        }
    }
    sqlite3_close(copy);
    return ok;
}


static bool migrate_messages(void)
{
    sqlite3_stmt *stmt = prepare_sql(
        "SELECT COUNT(*) FROM pragma_table_info('messages') WHERE pk > 0");
    if (!stmt)
        return false;
    bool read = sqlite3_step(stmt) == SQLITE_ROW;
    int keys = read ? sqlite3_column_int(stmt, 0) : 0;
    sqlite3_finalize(stmt);
    if (!read)
        return false;
    if (keys != 1)
        return true;
    bool ok = exec_sql("BEGIN IMMEDIATE;") &&
              exec_sql("ALTER TABLE messages RENAME TO messages_old;"
                       "DROP INDEX IF EXISTS idx_messages_channel;") &&
              exec_sql(k_schema) &&
              exec_sql("INSERT INTO messages SELECT * FROM messages_old;"
                       "DROP TABLE messages_old;") &&
              exec_sql("COMMIT;");
    if (!ok)
        exec_sql("ROLLBACK;");
    return ok;
}

static cJSON *ensure_array_l(cJSON *obj, const char *key)
{
    if (!obj)
        return NULL;
    cJSON *array = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsArray(array))
        return array;
    if (array)
        cJSON_Delete(cJSON_DetachItemFromObjectCaseSensitive(obj, key));
    array = cJSON_CreateArray();
    if (array)
        cJSON_AddItemToObject(obj, key, array);
    return array;
}

bool local_db_open(const char *data_dir, char *error, size_t error_size)
{
    set_error(error, error_size, "");
    g_read_failed = g_bad_row = false;
    if (!data_dir || !data_dir[0]) {
        set_error(error, error_size, "Local data directory is unavailable.");
        return false;
    }
    if (g_db)
        local_db_close();
    snprintf(g_db_path, sizeof(g_db_path), "%s/aroma_community_chat.db",
             data_dir);
    int rc = sqlite3_open_v2(
        g_db_path, &g_db,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
        NULL);
    if (rc != SQLITE_OK) {
        if (error && error_size > 0) {
            snprintf(error, error_size, "%s",
                     g_db ? sqlite3_errmsg(g_db) : "Could not open local database");
        }
        if (g_db) {
            sqlite3_close(g_db);
            g_db = NULL;
        }
        return false;
    }
    sqlite3_busy_timeout(g_db, 3000);
    if (!exec_sql("PRAGMA journal_mode=WAL;") ||
        !exec_sql("PRAGMA synchronous=NORMAL;") ||
        !exec_sql("PRAGMA foreign_keys=ON;") || !exec_sql(k_schema) ||
        !migrate_messages()) {
        set_error(error, error_size, sqlite3_errmsg(g_db));
        sqlite3_close(g_db);
        g_db = NULL;
        return false;
    }

    (void)exec_sql(
        "ALTER TABLE identity ADD COLUMN about TEXT NOT NULL DEFAULT '';");
    (void)exec_sql(
        "ALTER TABLE identity ADD COLUMN accent_color TEXT NOT NULL "
        "DEFAULT '#D0BCFF';");
    return true;
}

void local_db_close(void)
{
    rows_free(&g_saved);
    if (g_db) {
        sqlite3_close(g_db);
        g_db = NULL;
    }
    g_db_path[0] = '\0';
}

bool local_db_available(void)
{
    return g_db != NULL;
}

static char *load_identity_locked(size_t *out_len)
{
    if (out_len)
        *out_len = 0;
    if (!g_db)
        return NULL;
    sqlite3_stmt *stmt =
        prepare_sql("SELECT raw_json FROM identity WHERE id = 1");
    if (!stmt) {
        g_read_failed = true;
        return NULL;
    }
    char *result = NULL;
    if (next_row(stmt)) {
        const unsigned char *text = sqlite3_column_text(stmt, 0);
        if (text) {
            size_t len = strlen((const char *)text);
            result = malloc(len + 1);
            if (result) {
                memcpy(result, text, len + 1);
                if (out_len)
                    *out_len = len;
            }
        }
    }
    sqlite3_finalize(stmt);
    return result;
}

char *local_db_load_identity(size_t *out_len)
{
    pthread_mutex_lock(&g_lock);
    char *out = load_identity_locked(out_len);
    pthread_mutex_unlock(&g_lock);
    return out;
}

static bool save_identity_db(const char *json, size_t len)
{
    if (!g_db || !json || g_read_failed)
        return false;
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return false;
    }
    sqlite3_stmt *stmt = prepare_sql(
        "INSERT OR REPLACE INTO identity"
        " (id, peer_id, user_id, display_name, username, email, about,"
        "  accent_color, presence, notifications_enabled, friend_token,"
        "  raw_json)"
        " VALUES (1, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
    if (!stmt) {
        cJSON_Delete(root);
        return false;
    }
    bool ok =
        bind_text(stmt, 1, jstr_l(root, "peerId", "")) &&
        bind_int(stmt, 2, jint_l(root, "userId", 0)) &&
        bind_text(stmt, 3, jstr_l(root, "displayName", "")) &&
        bind_text(stmt, 4, jstr_l(root, "username", "")) &&
        bind_text(stmt, 5, jstr_l(root, "email", "")) &&
        bind_text(stmt, 6, jstr_l(root, "about", "")) &&
        bind_text(stmt, 7, jstr_l(root, "accentColor", "#D0BCFF")) &&
        bind_text(stmt, 8, jstr_l(root, "presence", "online")) &&
        bind_int(stmt, 9,
                 jbool_l(root, "notificationsEnabled", true) ? 1 : 0) &&
        bind_text(stmt, 10, jstr_l(root, "friendToken", "")) &&
        bind_text(stmt, 11, json);
    if (ok)
        ok = step_done(stmt);
    sqlite3_finalize(stmt);
    cJSON_Delete(root);
    return ok;
}

bool local_db_save_identity(const char *json, size_t len)
{
    pthread_mutex_lock(&g_lock);
    bool ok = save_identity_db(json, len);
    pthread_mutex_unlock(&g_lock);
    return ok;
}

static int row_cmp(const void *a, const void *b)
{
    const Row *x = a, *y = b;
    if (x->chat != y->chat)
        return x->chat < y->chat ? -1 : 1;
    if (x->direct != y->direct)
        return x->direct < y->direct ? -1 : 1;
    return (x->id > y->id) - (x->id < y->id);
}


static bool track_row(Rows *next, int chat, int direct, int guild,
                      const cJSON *message, const char *raw, bool *changed)
{
    uint64_t h = 14695981039346656037ULL ^ (uint64_t)guild;
    for (const unsigned char *p = (const unsigned char *)raw; *p; ++p)
        h = (h ^ *p) * 1099511628211ULL;
    Row row = {chat, direct, jint_l(message, "id", 0), h};
    if (next->len == next->cap) {
        size_t cap = next->cap ? next->cap * 2 : 1024;
        Row *v = realloc(next->v, cap * sizeof(*v));
        if (!v)
            return false;
        next->v = v;
        next->cap = cap;
    }
    next->v[next->len++] = row;
    const Row *old = g_saved.len ? bsearch(&row, g_saved.v, g_saved.len,
                                           sizeof(row), row_cmp) : NULL;
    *changed = !old || old->hash != h;
    return true;
}

static bool delete_removed(Rows *next)
{
    if (next->len)
        qsort(next->v, next->len, sizeof(*next->v), row_cmp);
    sqlite3_stmt *stmt = prepare_sql(
        "DELETE FROM messages WHERE channel_id = ? AND direct = ? AND id = ?");
    bool ok = stmt != NULL;
    for (size_t i = 0; ok && i < g_saved.len; ++i) {
        const Row *r = &g_saved.v[i];
        if (next->len && bsearch(r, next->v, next->len, sizeof(*r), row_cmp))
            continue;
        reset_stmt(stmt);
        ok = bind_int(stmt, 1, r->chat) && bind_int(stmt, 2, r->direct) &&
             bind_int(stmt, 3, r->id) && step_done(stmt);
    }
    sqlite3_finalize(stmt);
    return ok;
}

static bool save_store_db(const char *json, size_t len)
{
    if (!g_db || !json || g_read_failed)
        return false;
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return false;
    }

    bool ok = exec_sql("BEGIN IMMEDIATE;");
    if (!ok) {
        cJSON_Delete(root);
        return false;
    }

    static const char *const deletes[] = {
        "DELETE FROM channels;",
        "DELETE FROM guilds;",
        "DELETE FROM dms;",
        "DELETE FROM friends;",
        "DELETE FROM friend_requests;",
        "DELETE FROM known_peers;",
        "DELETE FROM attachments;",
        "DELETE FROM meta;",
    };
    for (size_t i = 0; ok && i < sizeof(deletes) / sizeof(deletes[0]); ++i)
        ok = exec_sql(deletes[i]);

    sqlite3_stmt *meta_stmt = NULL;
    if (ok) {
        meta_stmt = prepare_sql("INSERT OR REPLACE INTO meta(key, value) VALUES (?, ?)");
        if (!meta_stmt)
            ok = false;
    }
    if (ok) {
        char number[32];
        snprintf(number, sizeof(number), "%d", jint_l(root, "version", 1));
        ok = bind_text(meta_stmt, 1, "version") &&
             bind_text(meta_stmt, 2, number) && step_done(meta_stmt);
        reset_stmt(meta_stmt);
    }
    if (ok) {
        char number[32];
        snprintf(number, sizeof(number), "%d", jint_l(root, "nextId", 1000));
        ok = bind_text(meta_stmt, 1, "nextId") &&
             bind_text(meta_stmt, 2, number) && step_done(meta_stmt);
        reset_stmt(meta_stmt);
    }
    if (meta_stmt)
        sqlite3_finalize(meta_stmt);


    Rows next = {0};
    bool changed = false;
    if (ok && !g_saved.valid)
        ok = exec_sql("DELETE FROM messages;");

    sqlite3_stmt *guild_stmt = NULL;
    sqlite3_stmt *channel_stmt = NULL;
    sqlite3_stmt *message_stmt = NULL;
    sqlite3_stmt *dm_stmt = NULL;
    if (ok) {
        guild_stmt = prepare_sql(
            "INSERT OR REPLACE INTO guilds"
            " (id, name, description, icon_color, permissions, discoverable,"
            "  owner, raw_json) VALUES (?, ?, ?, ?, ?, ?, ?, ?)");
        channel_stmt = prepare_sql(
            "INSERT OR REPLACE INTO channels"
            " (id, guild_id, name, topic, kind, category, position,"
            "  last_read_message_id, raw_json) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)");
        message_stmt = prepare_sql(
            "INSERT OR REPLACE INTO messages"
            " (id, channel_id, direct, guild_id, sender_id, content,"
            "  created_at, reply_to_id, raw_json) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)");
        dm_stmt = prepare_sql(
            "INSERT OR REPLACE INTO dms"
            " (id, peer_peer_id, peer_user_id, peer_display_name,"
            "  peer_username, last_read_message_id, peer_last_read_message_id,"
            "  raw_json) VALUES (?, ?, ?, ?, ?, ?, ?, ?)");
        if (!guild_stmt || !channel_stmt || !message_stmt || !dm_stmt)
            ok = false;
    }


    if (ok) {
        cJSON *guilds = cJSON_GetObjectItemCaseSensitive(root, "guilds");
        cJSON *guild = NULL;
        cJSON_ArrayForEach(guild, guilds) {
            if (!ok)
                break;
            int guild_id = jint_l(guild, "id", 0);
            cJSON *guild_copy = duplicate_without(guild, "channels");
            char *raw = print_unformatted(guild_copy);
            cJSON_Delete(guild_copy);
            if (!raw) {
                ok = false;
                break;
            }
            reset_stmt(guild_stmt);
            ok = bind_int(guild_stmt, 1, guild_id) &&
                 bind_text(guild_stmt, 2, jstr_l(guild, "name", "Server")) &&
                 bind_text(guild_stmt, 3, jstr_l(guild, "description", "")) &&
                 bind_text(guild_stmt, 4, jstr_l(guild, "iconColor", "#D0BCFF")) &&
                 bind_int(guild_stmt, 5, jint_l(guild, "permissions", 31)) &&
                 bind_int(guild_stmt, 6, jbool_l(guild, "discoverable", true) ? 1 : 0) &&
                 bind_int(guild_stmt, 7, jbool_l(guild, "owner", true) ? 1 : 0) &&
                 bind_text(guild_stmt, 8, raw) && step_done(guild_stmt);
            cJSON_free(raw);
            if (!ok)
                break;

            cJSON *channels = cJSON_GetObjectItemCaseSensitive(guild, "channels");
            cJSON *channel = NULL;
            cJSON_ArrayForEach(channel, channels) {
                if (!ok)
                    break;
                int channel_id = jint_l(channel, "id", 0);
                cJSON *channel_copy = duplicate_without(channel, "messages");
                char *channel_raw = print_unformatted(channel_copy);
                cJSON_Delete(channel_copy);
                if (!channel_raw) {
                    ok = false;
                    break;
                }
                reset_stmt(channel_stmt);
                ok = bind_int(channel_stmt, 1, channel_id) &&
                     bind_int(channel_stmt, 2, guild_id) &&
                     bind_text(channel_stmt, 3, jstr_l(channel, "name", "channel")) &&
                     bind_text(channel_stmt, 4, jstr_l(channel, "topic", "")) &&
                     bind_text(channel_stmt, 5, jstr_l(channel, "kind", "text")) &&
                     bind_text(channel_stmt, 6, jstr_l(channel, "category", "")) &&
                     bind_int(channel_stmt, 7, jint_l(channel, "position", 0)) &&
                     bind_int(channel_stmt, 8, jint_l(channel, "lastReadMessageId", 0)) &&
                     bind_text(channel_stmt, 9, channel_raw) &&
                     step_done(channel_stmt);
                cJSON_free(channel_raw);
                if (!ok)
                    break;

                cJSON *messages =
                    cJSON_GetObjectItemCaseSensitive(channel, "messages");
                cJSON *message = NULL;
                cJSON_ArrayForEach(message, messages) {
                    if (!ok)
                        break;
                    char *message_raw = print_unformatted(message);
                    if (!message_raw) {
                        ok = false;
                        break;
                    }
                    ok = track_row(&next, channel_id, 0, guild_id, message,
                                   message_raw, &changed);
                    if (ok && changed) {
                        reset_stmt(message_stmt);
                        ok = bind_int(message_stmt, 1, jint_l(message, "id", 0)) &&
                             bind_int(message_stmt, 2, channel_id) &&
                             bind_int(message_stmt, 3, 0) &&
                             bind_int(message_stmt, 4, guild_id) &&
                             bind_int(message_stmt, 5, jint_l(message, "senderId", 0)) &&
                             bind_text(message_stmt, 6, jstr_l(message, "content", "")) &&
                             bind_text(message_stmt, 7, jstr_l(message, "createdAt", "")) &&
                             bind_int(message_stmt, 8, jint_l(message, "replyToId", 0)) &&
                             bind_text(message_stmt, 9, message_raw) &&
                             step_done(message_stmt);
                    }
                    cJSON_free(message_raw);
                }
            }
        }
    }

    if (ok) {
        cJSON *dms = cJSON_GetObjectItemCaseSensitive(root, "dms");
        cJSON *dm = NULL;
        cJSON_ArrayForEach(dm, dms) {
            if (!ok)
                break;
            int dm_id = jint_l(dm, "id", 0);
            cJSON *dm_copy = duplicate_without(dm, "messages");
            char *raw = print_unformatted(dm_copy);
            cJSON_Delete(dm_copy);
            if (!raw) {
                ok = false;
                break;
            }
            reset_stmt(dm_stmt);
            ok = bind_int(dm_stmt, 1, dm_id) &&
                 bind_text(dm_stmt, 2, jstr_l(dm, "peerPeerId", "")) &&
                 bind_int(dm_stmt, 3, jint_l(dm, "peerUserId", 0)) &&
                 bind_text(dm_stmt, 4, jstr_l(dm, "peerDisplayName", "")) &&
                 bind_text(dm_stmt, 5, jstr_l(dm, "peerUsername", "")) &&
                 bind_int(dm_stmt, 6, jint_l(dm, "lastReadMessageId", 0)) &&
                 bind_int(dm_stmt, 7, jint_l(dm, "peerLastReadMessageId", 0)) &&
                 bind_text(dm_stmt, 8, raw) && step_done(dm_stmt);
            cJSON_free(raw);
            if (!ok)
                break;

            cJSON *messages = cJSON_GetObjectItemCaseSensitive(dm, "messages");
            cJSON *message = NULL;
            cJSON_ArrayForEach(message, messages) {
                if (!ok)
                    break;
                char *message_raw = print_unformatted(message);
                if (!message_raw) {
                    ok = false;
                    break;
                }
                ok = track_row(&next, dm_id, 1, 0, message,
                               message_raw, &changed);
                if (ok && changed) {
                    reset_stmt(message_stmt);
                    ok = bind_int(message_stmt, 1, jint_l(message, "id", 0)) &&
                         bind_int(message_stmt, 2, dm_id) &&
                         bind_int(message_stmt, 3, 1) &&
                         bind_int(message_stmt, 4, 0) &&
                         bind_int(message_stmt, 5, jint_l(message, "senderId", 0)) &&
                         bind_text(message_stmt, 6, jstr_l(message, "content", "")) &&
                         bind_text(message_stmt, 7, jstr_l(message, "createdAt", "")) &&
                         bind_int(message_stmt, 8, jint_l(message, "replyToId", 0)) &&
                         bind_text(message_stmt, 9, message_raw) &&
                         step_done(message_stmt);
                }
                cJSON_free(message_raw);
            }
        }
    }

    if (ok)
        ok = delete_removed(&next);
    if (guild_stmt)
        sqlite3_finalize(guild_stmt);
    if (channel_stmt)
        sqlite3_finalize(channel_stmt);
    if (message_stmt)
        sqlite3_finalize(message_stmt);
    if (dm_stmt)
        sqlite3_finalize(dm_stmt);

    sqlite3_stmt *friend_stmt = NULL;
    if (ok) {
        friend_stmt = prepare_sql(
            "INSERT OR REPLACE INTO friends"
            " (user_id, peer_id, display_name, username, presence, raw_json)"
            " VALUES (?, ?, ?, ?, ?, ?)");
        cJSON *friends = cJSON_GetObjectItemCaseSensitive(root, "friends");
        cJSON *entry = NULL;
        cJSON_ArrayForEach(entry, friends) {
            if (!ok)
                break;
            char *raw = print_unformatted(entry);
            if (!raw) {
                ok = false;
                break;
            }
            reset_stmt(friend_stmt);
            ok = bind_int(friend_stmt, 1, jint_l(entry, "id", 0)) &&
                 bind_text(friend_stmt, 2, jstr_l(entry, "peerId", "")) &&
                 bind_text(friend_stmt, 3, jstr_l(entry, "displayName", "User")) &&
                 bind_text(friend_stmt, 4, jstr_l(entry, "username", "")) &&
                 bind_text(friend_stmt, 5, jstr_l(entry, "presence", "offline")) &&
                 bind_text(friend_stmt, 6, raw) && step_done(friend_stmt);
            cJSON_free(raw);
        }
    }
    if (friend_stmt)
        sqlite3_finalize(friend_stmt);

    sqlite3_stmt *request_stmt = NULL;
    if (ok) {
        request_stmt = prepare_sql(
            "INSERT OR REPLACE INTO friend_requests"
            " (id, direction, user_id, peer_id, display_name, username,"
            "  created_at, raw_json) VALUES (?, ?, ?, ?, ?, ?, ?, ?)");
        static const char *const directions[] = {"incoming", "outgoing"};
        static const char *const keys[] = {"incoming", "outgoing"};
        for (size_t d = 0; ok && d < 2; ++d) {
            cJSON *requests = cJSON_GetObjectItemCaseSensitive(root, keys[d]);
            cJSON *entry = NULL;
            cJSON_ArrayForEach(entry, requests) {
                if (!ok)
                    break;
                cJSON *user = cJSON_GetObjectItemCaseSensitive(entry, "user");
                char *raw = print_unformatted(entry);
                if (!raw) {
                    ok = false;
                    break;
                }
                reset_stmt(request_stmt);
                ok = bind_int(request_stmt, 1, jint_l(entry, "id", 0)) &&
                     bind_text(request_stmt, 2, directions[d]) &&
                     bind_int(request_stmt, 3, jint_l(user, "id", 0)) &&
                     bind_text(request_stmt, 4, jstr_l(user, "peerId", "")) &&
                     bind_text(request_stmt, 5, jstr_l(user, "displayName", "User")) &&
                     bind_text(request_stmt, 6, jstr_l(user, "username", "")) &&
                     bind_text(request_stmt, 7, jstr_l(entry, "createdAt", "")) &&
                     bind_text(request_stmt, 8, raw) && step_done(request_stmt);
                cJSON_free(raw);
            }
        }
    }
    if (request_stmt)
        sqlite3_finalize(request_stmt);

    sqlite3_stmt *known_stmt = NULL;
    if (ok) {
        known_stmt = prepare_sql(
            "INSERT OR REPLACE INTO known_peers"
            " (peer_id, user_id, display_name, username, email, presence,"
            "  host, port, raw_json) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)");
        cJSON *known = cJSON_GetObjectItemCaseSensitive(root, "knownPeers");
        cJSON *entry = NULL;
        cJSON_ArrayForEach(entry, known) {
            if (!ok)
                break;
            const char *peer_id = jstr_l(entry, "peerId", "");
            if (!peer_id[0])
                continue;
            char *raw = print_unformatted(entry);
            if (!raw) {
                ok = false;
                break;
            }
            reset_stmt(known_stmt);
            ok = bind_text(known_stmt, 1, peer_id) &&
                 bind_int(known_stmt, 2, jint_l(entry, "userId", 0)) &&
                 bind_text(known_stmt, 3, jstr_l(entry, "displayName", "User")) &&
                 bind_text(known_stmt, 4, jstr_l(entry, "username", "")) &&
                 bind_text(known_stmt, 5, jstr_l(entry, "email", "")) &&
                 bind_text(known_stmt, 6, jstr_l(entry, "presence", "offline")) &&
                 bind_text(known_stmt, 7, jstr_l(entry, "host", "")) &&
                 bind_int(known_stmt, 8, jint_l(entry, "port", 0)) &&
                 bind_text(known_stmt, 9, raw) && step_done(known_stmt);
            cJSON_free(raw);
        }
    }
    if (known_stmt)
        sqlite3_finalize(known_stmt);

    sqlite3_stmt *attachment_stmt = NULL;
    if (ok) {
        attachment_stmt = prepare_sql(
            "INSERT OR REPLACE INTO attachments"
            " (id, filename, stored_name, content_type, size, raw_json)"
            " VALUES (?, ?, ?, ?, ?, ?)");
        cJSON *attachments =
            cJSON_GetObjectItemCaseSensitive(root, "attachments");
        cJSON *entry = NULL;
        cJSON_ArrayForEach(entry, attachments) {
            if (!ok)
                break;
            char *raw = print_unformatted(entry);
            if (!raw) {
                ok = false;
                break;
            }
            reset_stmt(attachment_stmt);
            ok = bind_int(attachment_stmt, 1, jint_l(entry, "id", 0)) &&
                 bind_text(attachment_stmt, 2, jstr_l(entry, "filename", "attachment")) &&
                 bind_text(attachment_stmt, 3, jstr_l(entry, "storedName", "")) &&
                 bind_text(attachment_stmt, 4, jstr_l(entry, "contentType", "")) &&
                 bind_int64(attachment_stmt, 5,
                            (sqlite3_int64)jint_l(entry, "size", 0)) &&
                 bind_text(attachment_stmt, 6, raw) && step_done(attachment_stmt);
            cJSON_free(raw);
        }
    }
    if (attachment_stmt)
        sqlite3_finalize(attachment_stmt);

    if (ok)
        ok = exec_sql("COMMIT;");
    if (ok) {
        rows_free(&g_saved);
        g_saved = next;
        g_saved.valid = true;
    } else {
        exec_sql("ROLLBACK;");
        rows_free(&next);
    }
    cJSON_Delete(root);
    return ok;
}

bool local_db_save_store(const char *json, size_t len)
{
    pthread_mutex_lock(&g_lock);
    bool ok = save_store_db(json, len);
    pthread_mutex_unlock(&g_lock);
    return ok;
}

static cJSON *find_guild_in(cJSON *root, int guild_id)
{
    cJSON *guilds = cJSON_GetObjectItemCaseSensitive(root, "guilds");
    cJSON *guild = NULL;
    cJSON_ArrayForEach(guild, guilds) {
        if (jint_l(guild, "id", 0) == guild_id)
            return guild;
    }
    return NULL;
}

static cJSON *find_channel_in(cJSON *guild, int channel_id)
{
    if (!guild)
        return NULL;
    cJSON *channels = cJSON_GetObjectItemCaseSensitive(guild, "channels");
    cJSON *channel = NULL;
    cJSON_ArrayForEach(channel, channels) {
        if (jint_l(channel, "id", 0) == channel_id)
            return channel;
    }
    return NULL;
}

static cJSON *find_dm_in(cJSON *root, int dm_id)
{
    cJSON *dms = cJSON_GetObjectItemCaseSensitive(root, "dms");
    cJSON *dm = NULL;
    cJSON_ArrayForEach(dm, dms) {
        if (jint_l(dm, "id", 0) == dm_id)
            return dm;
    }
    return NULL;
}

static void load_array_table(const char *sql, const char *array_key,
                             cJSON *root, bool *any_out)
{
    sqlite3_stmt *stmt = prepare_sql(sql);
    if (!stmt) {
        g_read_failed = true;
        return;
    }
    cJSON *array = ensure_array_l(root, array_key);
    while (next_row(stmt)) {
        cJSON *item = parse_text_column(stmt, 0);
        if (item && array) {
            cJSON_AddItemToArray(array, item);
            if (any_out)
                *any_out = true;
        } else {
            cJSON_Delete(item);
        }
    }
    sqlite3_finalize(stmt);
}

static char *load_store_locked(size_t *out_len)
{
    if (out_len)
        *out_len = 0;
    if (!g_db)
        return NULL;

    cJSON *root = cJSON_CreateObject();
    if (!root)
        return NULL;
    bool any = false;
    int version = 1;
    int next_id = 0;

    sqlite3_stmt *meta = prepare_sql("SELECT key, value FROM meta");
    if (meta) {
        while (next_row(meta)) {
            const char *key = (const char *)sqlite3_column_text(meta, 0);
            const char *value = (const char *)sqlite3_column_text(meta, 1);
            if (!key || !value)
                continue;
            if (strcmp(key, "version") == 0)
                version = atoi(value);
            else if (strcmp(key, "nextId") == 0)
                next_id = atoi(value);
        }
        sqlite3_finalize(meta);
    } else {
        g_read_failed = true;
    }
    cJSON_AddNumberToObject(root, "version", version > 0 ? version : 1);
    cJSON_AddNumberToObject(root, "nextId", next_id > 0 ? next_id : 1000);
    cJSON_AddArrayToObject(root, "guilds");
    cJSON_AddArrayToObject(root, "dms");
    cJSON_AddArrayToObject(root, "friends");
    cJSON_AddArrayToObject(root, "incoming");
    cJSON_AddArrayToObject(root, "outgoing");
    cJSON_AddArrayToObject(root, "knownPeers");
    cJSON_AddArrayToObject(root, "attachments");

    sqlite3_stmt *guilds =
        prepare_sql("SELECT id, raw_json FROM guilds ORDER BY rowid");
    if (guilds) {
        cJSON *array = cJSON_GetObjectItemCaseSensitive(root, "guilds");
        while (next_row(guilds)) {
            int guild_id = sqlite3_column_int(guilds, 0);
            cJSON *guild = parse_text_column(guilds, 1);
            if (!guild)
                continue;
            if (!cJSON_GetObjectItemCaseSensitive(guild, "id"))
                cJSON_AddNumberToObject(guild, "id", guild_id);
            cJSON_DeleteItemFromObjectCaseSensitive(guild, "channels");
            cJSON_AddArrayToObject(guild, "channels");
            cJSON_AddItemToArray(array, guild);
            any = true;
        }
        sqlite3_finalize(guilds);
    } else {
        g_read_failed = true;
    }

    sqlite3_stmt *channels = prepare_sql(
        "SELECT guild_id, raw_json FROM channels ORDER BY rowid");
    if (channels) {
        while (next_row(channels)) {
            int guild_id = sqlite3_column_int(channels, 0);
            cJSON *channel = parse_text_column(channels, 1);
            if (!channel)
                continue;
            cJSON *guild = find_guild_in(root, guild_id);
            if (!guild) {
                cJSON_Delete(channel);
                continue;
            }
            cJSON_DeleteItemFromObjectCaseSensitive(channel, "messages");
            cJSON_AddArrayToObject(channel, "messages");
            cJSON *list = ensure_array_l(guild, "channels");
            if (list) {
                cJSON_AddItemToArray(list, channel);
                any = true;
            } else {
                cJSON_Delete(channel);
            }
        }
        sqlite3_finalize(channels);
    } else {
        g_read_failed = true;
    }

    sqlite3_stmt *dms =
        prepare_sql("SELECT id, raw_json FROM dms ORDER BY rowid");
    if (dms) {
        cJSON *array = cJSON_GetObjectItemCaseSensitive(root, "dms");
        while (next_row(dms)) {
            int dm_id = sqlite3_column_int(dms, 0);
            cJSON *dm = parse_text_column(dms, 1);
            if (!dm)
                continue;
            if (!cJSON_GetObjectItemCaseSensitive(dm, "id"))
                cJSON_AddNumberToObject(dm, "id", dm_id);
            cJSON_DeleteItemFromObjectCaseSensitive(dm, "messages");
            cJSON_AddArrayToObject(dm, "messages");
            ensure_array_l(dm, "recipients");
            cJSON_AddItemToArray(array, dm);
            any = true;
        }
        sqlite3_finalize(dms);
    } else {
        g_read_failed = true;
    }

    sqlite3_stmt *messages = prepare_sql(
        "SELECT channel_id, direct, guild_id, raw_json FROM messages"
        " ORDER BY created_at, id");
    if (messages) {
        while (next_row(messages)) {
            int channel_id = sqlite3_column_int(messages, 0);
            int direct = sqlite3_column_int(messages, 1);
            int guild_id = sqlite3_column_int(messages, 2);
            cJSON *message = parse_text_column(messages, 3);
            if (!message)
                continue;
            cJSON *channel = NULL;
            if (direct)
                channel = find_dm_in(root, channel_id);
            else
                channel = find_channel_in(find_guild_in(root, guild_id),
                                          channel_id);
            if (!channel) {
                cJSON_Delete(message);
                continue;
            }
            cJSON *list = ensure_array_l(channel, "messages");
            if (list) {
                cJSON_AddItemToArray(list, message);
                any = true;
            } else {
                cJSON_Delete(message);
            }
        }
        sqlite3_finalize(messages);
    } else {
        g_read_failed = true;
    }

    load_array_table(
        "SELECT raw_json FROM friends ORDER BY rowid", "friends", root, &any);
    load_array_table(
        "SELECT raw_json FROM friend_requests WHERE direction = 'incoming'"
        " ORDER BY rowid",
        "incoming", root, &any);
    load_array_table(
        "SELECT raw_json FROM friend_requests WHERE direction = 'outgoing'"
        " ORDER BY rowid",
        "outgoing", root, &any);
    load_array_table(
        "SELECT raw_json FROM known_peers ORDER BY rowid", "knownPeers",
        root, &any);
    load_array_table(
        "SELECT raw_json FROM attachments ORDER BY rowid", "attachments",
        root, &any);

    if (g_bad_row && !backup_damaged())
        g_read_failed = true;
    g_bad_row = false;
    if (g_read_failed || !any) {
        cJSON_Delete(root);
        return NULL;
    }
    char *text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (text && out_len)
        *out_len = strlen(text);
    return text;
}

char *local_db_load_store(size_t *out_len)
{
    pthread_mutex_lock(&g_lock);
    char *out = load_store_locked(out_len);
    pthread_mutex_unlock(&g_lock);
    return out;
}

#endif
