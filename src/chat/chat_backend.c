#include "app_state.h"

 int json_number(const cJSON *object, const char *name)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, name);
    if (!cJSON_IsNumber(item) || item->valuedouble < 0 ||
        item->valuedouble > 2147483647.0)
        return -1;
    return item->valueint;
}

 bool copy_json_text(char *output, size_t output_size,
                           const cJSON *object, const char *name)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(object, name);
    if (!output || output_size == 0 || !cJSON_IsString(item) ||
        !item->valuestring)
        return false;
    snprintf(output, output_size, "%s", item->valuestring);
    return true;
}

 void show_backend_error(const char *action)
{
    char status[320];
    snprintf(status, sizeof(status), "%s: %s", action,
             p2p_error(&g.backend));
    set_status(status);
}

static void format_message_time(const char *iso, char *output, size_t output_size)
{
    if (!output || output_size == 0)
        return;
    if (!iso || !iso[0]) {
        snprintf(output, output_size, "Now");
        return;
    }
    size_t length = strlen(iso);
    if (length >= 16 && iso[10] == 'T')
        snprintf(output, output_size, "%.2s:%.2s", iso + 11, iso + 14);
    else
        snprintf(output, output_size, "%s", iso);
}

static void parse_message_attachments(const cJSON *item, char *output,
                                      size_t output_size)
{
    if (!output || output_size == 0)
        return;
    output[0] = '\0';
    const cJSON *attachments =
        cJSON_GetObjectItemCaseSensitive(item, "attachments");
    if (!cJSON_IsArray(attachments))
        return;
    size_t used = 0;
    int count = cJSON_GetArraySize(attachments);
    for (int i = 0; i < count; ++i) {
        const cJSON *attachment = cJSON_GetArrayItem(attachments, i);
        const cJSON *filename =
            cJSON_GetObjectItemCaseSensitive(attachment, "filename");
        if (!cJSON_IsString(filename) || !filename->valuestring[0])
            continue;
        if (used > 0 && used + 2 < output_size) {
            output[used++] = ',';
            output[used++] = ' ';
            output[used] = '\0';
        }
        size_t length = strlen(filename->valuestring);
        if (used + length + 1 > output_size)
            length = output_size - used - 1;
        memcpy(output + used, filename->valuestring, length);
        used += length;
        output[used] = '\0';
    }
}

static bool parse_message_item(const cJSON *item, ChatMessage *message)
{
    if (!item || !message)
        return false;
    memset(message, 0, sizeof(*message));
    message->id = json_number(item, "id");
    message->sender_id = json_number(item, "senderId");
    const cJSON *author = cJSON_GetObjectItemCaseSensitive(item, "author");
    if (message->id < 1 || message->sender_id < 1 ||
        !cJSON_IsObject(author) ||
        !copy_json_text(message->name, sizeof(message->name), author,
                        "displayName")) {
        return false;
    }
    (void)copy_json_text(message->text, sizeof(message->text), item, "content");
    char created_at[48];
    if (copy_json_text(created_at, sizeof(created_at), item, "createdAt")) {
        snprintf(message->created_at, sizeof(message->created_at), "%s", created_at);
        format_message_time(created_at, message->time, sizeof(message->time));
    } else {
        snprintf(message->time, sizeof(message->time), "Now");
    }
    const cJSON *edited_at =
        cJSON_GetObjectItemCaseSensitive(item, "editedAt");
    message->edited = cJSON_IsString(edited_at) && edited_at->valuestring &&
                      edited_at->valuestring[0];
    const cJSON *pinned = cJSON_GetObjectItemCaseSensitive(item, "pinned");
    message->pinned = cJSON_IsTrue(pinned);
    int reply_to = json_number(item, "replyToId");
    message->reply_to_id = reply_to > 0 ? reply_to : 0;
    const cJSON *reply = cJSON_GetObjectItemCaseSensitive(item, "replyTo");
    if (cJSON_IsObject(reply)) {
        (void)copy_json_text(message->reply_to_name, sizeof(message->reply_to_name),
                             reply, "senderName");
        (void)copy_json_text(message->reply_to_text, sizeof(message->reply_to_text),
                             reply, "content");
    }
    int voice_ms = json_number(item, "voiceMs");
    message->voice_ms = voice_ms > 0 ? voice_ms : 0;
    message->missed_call =
        cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(item, "missedCall"));
    const cJSON *attachments =
        cJSON_GetObjectItemCaseSensitive(item, "attachments");
    message->attachment_count =
        cJSON_IsArray(attachments) ? cJSON_GetArraySize(attachments) : 0;
    parse_message_attachments(item, message->attachments,
                              sizeof(message->attachments));
    message->image_mask = 0;
    for (int i = 0; i < message->attachment_count &&
                    i < PENDING_ATTACHMENT_LIMIT; ++i) {
        const cJSON *attachment = cJSON_GetArrayItem(attachments, i);
        int attachment_id = json_number(attachment, "id");
        message->attachment_ids[i] = attachment_id > 0 ? attachment_id : 0;
        const cJSON *name =
            cJSON_GetObjectItemCaseSensitive(attachment, "filename");
        const char *dot =
            cJSON_IsString(name) ? strrchr(name->valuestring, '.') : NULL;
        if (dot && (!strcasecmp(dot, ".png") || !strcasecmp(dot, ".jpg") ||
                    !strcasecmp(dot, ".jpeg") || !strcasecmp(dot, ".gif") ||
                    !strcasecmp(dot, ".bmp")))
            message->image_mask |= 1u << i;
    }
    return true;
}


 bool history_at_bottom(void)
{
    int y = 0, height = 0;
    aroma_container_get_scroll(g.messages, NULL, &y);
    aroma_container_get_content_size(g.messages, NULL, &height);
    return y >= height - dp(g.chat_height) - dp(HISTORY_EDGE_PX);
}

 bool backend_load_messages(int channel_index, bool *changed)
{
    if (channel_index < 0 || channel_index >= g.channel_count)
        return false;
    ChatChannel *channel = &g.channels[channel_index];
    char path[128];
    snprintf(path, sizeof(path), "/api/channels/%d/messages?limit=%d",
             channel->id, MESSAGE_LIMIT);
    bool active = channel_index == g.active_channel;
    cJSON *query = active ? cJSON_CreateObject() : NULL;
    if (query && s_history.channel_id == channel->id) {

        if (s_history.until_id > 0 && !history_at_bottom())
            s_history.pinned = true;
        if (s_history.pinned) {
            cJSON *until = cJSON_AddObjectToObject(query, "until");
            cJSON_AddNumberToObject(until, "id", s_history.until_id);
            cJSON_AddStringToObject(until, "createdAt", s_history.until_at);
            cJSON_AddNumberToObject(query, "shift", s_history.shift);
        }
        s_history.shift = 0;
    }
    if (query)
        cJSON_AddStringToObject(query, "search", g.message_search_query);
    cJSON *root = p2p_request(&g.backend, "GET", path, query);
    cJSON_Delete(query);
    cJSON *items = root
                       ? cJSON_GetObjectItemCaseSensitive(root, "messages")
                       : NULL;
    if (!cJSON_IsArray(items)) {
        cJSON_Delete(root);
        if (g.backend.error[0] == '\0')
            snprintf(g.backend.error, sizeof(g.backend.error),
                     "Local chat data returned an invalid message list.");
        return false;
    }

    int item_count = cJSON_GetArraySize(items);
    int first_item = item_count > MESSAGE_LIMIT ? item_count - MESSAGE_LIMIT : 0;
    ChatMessage *loaded = calloc(MESSAGE_LIMIT, sizeof(*loaded));
    if (!loaded) {
        cJSON_Delete(root);
        snprintf(g.backend.error, sizeof(g.backend.error),
                 "Out of memory loading messages.");
        return false;
    }
    int loaded_count = 0;
    for (int i = first_item; i < item_count; ++i) {
        const cJSON *item = cJSON_GetArrayItem(items, i);

        if (!parse_message_item(item, &loaded[loaded_count]))
            continue;
        ++loaded_count;
    }
    bool has_older = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "hasOlder"));
    bool has_newer = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "hasNewer"));
    cJSON_Delete(root);

    bool differs = channel->message_count != loaded_count;
    if (active) {
        differs = differs || has_older != s_history.has_older ||
                  has_newer != s_history.has_newer;
        if (has_newer && !s_history.has_newer)
            set_status("New messages below");
        s_history.has_older = has_older;
        s_history.has_newer = has_newer;
    }
    for (int i = 0; !differs && i < loaded_count; ++i) {
        const ChatMessage *old_message = &channel->messages[i];
        const ChatMessage *new_message = &loaded[i];
        differs = old_message->id != new_message->id ||
                  old_message->sender_id != new_message->sender_id ||
                  old_message->pinned != new_message->pinned ||
                  old_message->edited != new_message->edited ||
                  old_message->reply_to_id != new_message->reply_to_id ||
                  old_message->attachment_count != new_message->attachment_count ||
                  strcmp(old_message->text, new_message->text) != 0 ||
                  strcmp(old_message->name, new_message->name) != 0 ||
                  strcmp(old_message->time, new_message->time) != 0 ||
                  strcmp(old_message->attachments, new_message->attachments) !=
                      0;
    }
    if (differs) {
        memcpy(channel->messages, loaded,
               MESSAGE_LIMIT * sizeof(*loaded));
        channel->message_count = loaded_count;
    }
    free(loaded);
    if (changed)
        *changed = differs;
    return true;
}

 int find_channel_by_id(int id)
{
    for (int i = 0; i < g.channel_count; ++i) {
        if (g.channels[i].id == id)
            return i;
    }
    return -1;
}

#ifdef __ANDROID__
static atomic_int s_mic_perm_state;
static int s_mic_perm_action;
static int s_mic_perm_channel_id;

 void on_mic_permission_result(const char *permission, bool granted)
{
    (void)permission;
    atomic_store_explicit(&s_mic_perm_state,
                          granted ? MIC_PERM_GRANTED : MIC_PERM_DENIED,
                          memory_order_release);
}


 bool android_prepare_microphone(int action, int channel_id)
{
    if (aroma_android_check_permission("android.permission.RECORD_AUDIO"))
        return true;
    int expected = MIC_PERM_IDLE;
    if (!atomic_compare_exchange_strong(&s_mic_perm_state, &expected,
                                        MIC_PERM_PENDING)) {
        if (expected == MIC_PERM_PENDING)
            set_status("Waiting for microphone permission…");
        else
            set_status("Microphone permission denied. Enable it in Settings.");
        return false;
    }
    s_mic_perm_action = action;
    s_mic_perm_channel_id = channel_id;
    const char *permissions[1] = { "android.permission.RECORD_AUDIO" };
    aroma_android_request_permissions_cb(permissions, 1,
                                         on_mic_permission_result);
    set_status("Allow microphone access for calls and voice messages.");
    return false;
}

 void poll_mic_permission(void)
{
    int state = atomic_load_explicit(&s_mic_perm_state, memory_order_acquire);
    if (state != MIC_PERM_GRANTED && state != MIC_PERM_DENIED)
        return;
    int action = s_mic_perm_action;
    int channel_id = s_mic_perm_channel_id;
    s_mic_perm_action = MIC_ACTION_NONE;
    s_mic_perm_channel_id = 0;
    atomic_store_explicit(&s_mic_perm_state, MIC_PERM_IDLE,
                          memory_order_release);
    if (state == MIC_PERM_DENIED) {
        if (action == MIC_ACTION_JOIN_CALL)
            set_status("Microphone permission is required for calls.");
        else if (action == MIC_ACTION_VOICE_NOTE)
            set_status("Microphone permission is required for voice messages.");
        return;
    }
    if (action == MIC_ACTION_JOIN_CALL) {
        int channel_index = find_channel_by_id(channel_id);
        if (channel_index >= 0)
            (void)finish_voice_join(channel_index);
        else
            set_status("That voice room is no longer available.");
    } else if (action == MIC_ACTION_VOICE_NOTE) {
        (void)on_mic_clicked(NULL, NULL);
    }
}


atomic_int s_android_picker_state;
static char s_android_picker_path[1024];

 void on_android_document_picked(const char *path)
{
    if (path && path[0]) {
        snprintf(s_android_picker_path, sizeof(s_android_picker_path), "%s",
                 path);
        atomic_store_explicit(&s_android_picker_state, PICKER_READY,
                              memory_order_release);
    } else {
        atomic_store_explicit(&s_android_picker_state, PICKER_CANCELLED,
                              memory_order_release);
    }
}

 void poll_android_document(void)
{
    int state = atomic_load_explicit(&s_android_picker_state,
                                     memory_order_acquire);
    if (state != PICKER_READY && state != PICKER_CANCELLED)
        return;
    if (state == PICKER_CANCELLED) {
        atomic_store_explicit(&s_android_picker_state, PICKER_IDLE,
                              memory_order_release);
        set_status("No file selected");
        return;
    }
    char path[1024];
    snprintf(path, sizeof(path), "%s", s_android_picker_path);
    atomic_store_explicit(&s_android_picker_state, PICKER_IDLE,
                          memory_order_release);
    if (!g.backend.ready) {
        set_status("Finish setting up your profile first.");
        unlink(path);
        return;
    }
    if (g.active_channel < 0 || g.active_channel >= g.channel_count ||
        g.channels[g.active_channel].voice) {
        set_status("Choose a text channel before attaching a file.");
        unlink(path);
        return;
    }
    if (g.pending_attachment_count >= PENDING_ATTACHMENT_LIMIT) {
        set_status("You can attach up to 10 files per message.");
        unlink(path);
        return;
    }
    int before = g.pending_attachment_count;
    (void)on_attach_submit(NULL, path, NULL);
    if (g.pending_attachment_count == before) {
        const char *error = p2p_error(&g.backend);
        set_status(error[0] ? error : "Could not attach that file.");
    }
    unlink(path);
}
#endif

 int find_channel_by_name(const char *name, bool direct)
{
    for (int i = 0; i < g.channel_count; ++i) {
        if (g.channels[i].direct == direct &&
            strcmp(g.channels[i].name, name) == 0)
            return i;
    }
    return -1;
}

 int find_channel_by_guild_and_name(int guild_id, const char *name)
{
    for (int i = 0; i < g.channel_count; ++i) {
        if (!g.channels[i].direct && g.channels[i].guild_id == guild_id &&
            strcmp(g.channels[i].name, name) == 0)
            return i;
    }
    for (int i = 0; i < g.channel_count; ++i) {
        if (!g.channels[i].direct && g.channels[i].guild_id == guild_id)
            return i;
    }
    return -1;
}

 bool backend_mark_read(int channel_index)
{
    if (!g.backend.ready || channel_index < 0 ||
        channel_index >= g.channel_count)
        return false;
    ChatChannel *channel = &g.channels[channel_index];
    if (channel->id < 1)
        return false;
    char path[96];
    snprintf(path, sizeof(path), "/api/channels/%d/read", channel->id);
    cJSON *body = cJSON_CreateObject();
    if (!body)
        return false;
    cJSON *result = p2p_request(&g.backend, "POST", path, body);
    cJSON_Delete(body);
    if (!result)
        return false;
    cJSON_Delete(result);
    channel->unread_count = 0;
    return true;
}

 bool backend_load_channels(void)
{
    int active_id = g.active_channel >= 0 &&
                            g.active_channel < g.channel_count
                        ? g.channels[g.active_channel].id
                        : 0;
    cJSON *guild_root =
        p2p_request(&g.backend, "GET", "/api/guilds", NULL);
    cJSON *guild_items = guild_root
                             ? cJSON_GetObjectItemCaseSensitive(guild_root,
                                                                "guilds")
                             : NULL;
    int guild_count =
        cJSON_IsArray(guild_items) ? cJSON_GetArraySize(guild_items) : -1;
    if (guild_count < 0) {
        cJSON_Delete(guild_root);
        if (g.backend.error[0] == '\0')
            snprintf(g.backend.error, sizeof(g.backend.error),
                     "Local chat data returned an invalid server list.");
        return false;
    }
    if (guild_count > GUILD_LIMIT)
        guild_count = GUILD_LIMIT;

    ChatChannel *loaded = calloc(CHANNEL_LIMIT, sizeof(*loaded));
    ChatGuild *loaded_guilds = calloc(GUILD_LIMIT, sizeof(*loaded_guilds));
    if (!loaded || !loaded_guilds) {
        free(loaded);
        free(loaded_guilds);
        cJSON_Delete(guild_root);
        snprintf(g.backend.error, sizeof(g.backend.error),
                 "Out of memory loading servers.");
        return false;
    }
    int loaded_guild_count = 0;
    int loaded_count = 0;
    for (int i = 0; i < guild_count; ++i) {
        const cJSON *item = cJSON_GetArrayItem(guild_items, i);
        ChatGuild *guild = &loaded_guilds[loaded_guild_count];
        guild->id = json_number(item, "id");
        if (guild->id < 1 ||
            !copy_json_text(guild->name, sizeof(guild->name), item, "name")) {
            free(loaded);
            free(loaded_guilds);
            cJSON_Delete(guild_root);
            snprintf(g.backend.error, sizeof(g.backend.error),
                     "Local chat data returned an invalid server.");
            return false;
        }
        if (!copy_json_text(guild->description, sizeof(guild->description),
                            item, "description"))
            guild->description[0] = '\0';
        if (!copy_json_text(guild->icon_color, sizeof(guild->icon_color), item,
                            "iconColor"))
            snprintf(guild->icon_color, sizeof(guild->icon_color), "#5865F2");
        int member_count = json_number(item, "memberCount");
        guild->member_count = member_count >= 0 ? member_count : 0;
        int permissions_value = json_number(item, "permissions");
        guild->permissions = permissions_value >= 0 ? permissions_value : 0;
        guild->discoverable =
            cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(item, "discoverable"));
        guild->owner =
            cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(item, "owner"));
        ++loaded_guild_count;

        const cJSON *channels =
            cJSON_GetObjectItemCaseSensitive(item, "channels");
        if (!cJSON_IsArray(channels))
            continue;
        int channel_count = cJSON_GetArraySize(channels);
        for (int j = 0; j < channel_count; ++j) {
            if (loaded_count >= CHANNEL_LIMIT)
                break;
            const cJSON *channel_item = cJSON_GetArrayItem(channels, j);
            ChatChannel *channel = &loaded[loaded_count];
            channel->id = json_number(channel_item, "id");
            if (channel->id < 1 ||
                !copy_json_text(channel->name, sizeof(channel->name),
                                channel_item, "name")) {
                free(loaded);
                free(loaded_guilds);
                cJSON_Delete(guild_root);
                snprintf(g.backend.error, sizeof(g.backend.error),
                         "Local chat data returned an invalid channel.");
                return false;
            }
            if (!copy_json_text(channel->topic, sizeof(channel->topic),
                                channel_item, "topic"))
                channel->topic[0] = '\0';
            if (!copy_json_text(channel->kind, sizeof(channel->kind),
                                channel_item, "kind"))
                snprintf(channel->kind, sizeof(channel->kind), "text");
            if (!copy_json_text(channel->category, sizeof(channel->category),
                                channel_item, "category"))
                channel->category[0] = '\0';
            int position = json_number(channel_item, "position");
            channel->position = position >= 0 ? position : j;
            int unread = json_number(channel_item, "unreadCount");
            channel->unread_count = unread >= 0 ? unread : 0;
            channel->guild_id = guild->id;
            snprintf(channel->guild_name, sizeof(channel->guild_name), "%s",
                     guild->name);
            channel->direct = false;
            channel->voice = strcmp(channel->kind, "voice") == 0;
            channel->permissions = guild->permissions;
            {
                const cJSON *lm = cJSON_GetObjectItemCaseSensitive(channel_item, "lastMessage");
                if (cJSON_IsObject(lm)) {
                    (void)copy_json_text(channel->last_message_preview, sizeof(channel->last_message_preview), lm, "content");
                    (void)copy_json_text(channel->last_message_sender, sizeof(channel->last_message_sender), lm, "senderName");
                    char lm_created[48];
                    if (copy_json_text(lm_created, sizeof(lm_created), lm, "createdAt"))
                        format_message_time(lm_created, channel->last_message_time, sizeof(channel->last_message_time));
                }
            }
            ++loaded_count;
        }
    }
    cJSON_Delete(guild_root);

    cJSON *dm_root =
        p2p_request(&g.backend, "GET", "/api/dms", NULL);
    cJSON *dm_items = dm_root
                          ? cJSON_GetObjectItemCaseSensitive(dm_root,
                                                             "channels")
                          : NULL;
    if (!cJSON_IsArray(dm_items)) {
        free(loaded);
        free(loaded_guilds);
        cJSON_Delete(dm_root);
        if (g.backend.error[0] == '\0')
            snprintf(g.backend.error, sizeof(g.backend.error),
                     "Local chat data returned an invalid direct message list.");
        return false;
    }
    int dm_count = cJSON_GetArraySize(dm_items);
    for (int i = 0; i < dm_count && loaded_count < CHANNEL_LIMIT; ++i) {
        const cJSON *item = cJSON_GetArrayItem(dm_items, i);
        ChatChannel *channel = &loaded[loaded_count];
        channel->id = json_number(item, "id");
        if (channel->id < 1 ||
            !copy_json_text(channel->name, sizeof(channel->name), item,
                            "name")) {
            free(loaded);
            free(loaded_guilds);
            cJSON_Delete(dm_root);
            snprintf(g.backend.error, sizeof(g.backend.error),
                     "Local chat data returned an invalid conversation.");
            return false;
        }
        if (!copy_json_text(channel->kind, sizeof(channel->kind), item,
                            "kind"))
            snprintf(channel->kind, sizeof(channel->kind), "dm");
        int position = json_number(item, "position");
        channel->position = position >= 0 ? position : i;
        int unread = json_number(item, "unreadCount");
        channel->unread_count = unread >= 0 ? unread : 0;
        channel->guild_id = 0;
        channel->guild_name[0] = '\0';
        channel->direct = true;
        channel->voice = false;
        channel->peer_last_read_message_id = json_number(item, "peerLastReadMessageId");
        channel->peer_user_id = json_number(item, "peerUserId");
        (void)copy_json_text(channel->peer_presence, sizeof(channel->peer_presence), item, "peerPresence");
        const char *base =
            strcmp(channel->kind, "group_dm") == 0 ? "Group conversation"
                                                   : "Direct message";
        const cJSON *recipients =
            cJSON_GetObjectItemCaseSensitive(item, "recipients");
        char name_list[140] = "";
        if (cJSON_IsArray(recipients)) {
            int recipient_count = cJSON_GetArraySize(recipients);
            for (int r = 0; r < recipient_count; ++r) {
                const cJSON *recipient = cJSON_GetArrayItem(recipients, r);
                const cJSON *display_name =
                    cJSON_GetObjectItemCaseSensitive(recipient, "displayName");
                if (!cJSON_IsString(display_name) ||
                    !display_name->valuestring[0])
                    continue;
                size_t used = strlen(name_list);
                if (used > 0 && used + 2 < sizeof(name_list)) {
                    memcpy(name_list + used, ", ", 2);
                    used += 2;
                    name_list[used] = '\0';
                }
                if (used + 1 < sizeof(name_list))
                    snprintf(name_list + used, sizeof(name_list) - used, "%s",
                             display_name->valuestring);
            }
        }
        if (name_list[0])
            snprintf(channel->topic, sizeof(channel->topic), "%s", name_list);
        else
            snprintf(channel->topic, sizeof(channel->topic), "%s", base);
        {
            const cJSON *lm = cJSON_GetObjectItemCaseSensitive(item, "lastMessage");
            if (cJSON_IsObject(lm)) {
                (void)copy_json_text(channel->last_message_preview, sizeof(channel->last_message_preview), lm, "content");
                (void)copy_json_text(channel->last_message_sender, sizeof(channel->last_message_sender), lm, "senderName");
                char lm_created[48];
                if (copy_json_text(lm_created, sizeof(lm_created), lm, "createdAt"))
                    format_message_time(lm_created, channel->last_message_time, sizeof(channel->last_message_time));
            }
        }
        if (channel->peer_presence[0] && strcmp(channel->kind, "dm") == 0) {
            char topic[160];
            snprintf(topic, sizeof(topic), "%s · %s", base, channel->peer_presence);
            snprintf(channel->topic, sizeof(channel->topic), "%s", topic);
        }
        ++loaded_count;
    }
    cJSON_Delete(dm_root);

    memset(g.channels, 0, sizeof(g.channels));
    memcpy(g.channels, loaded, CHANNEL_LIMIT * sizeof(*loaded));
    g.channel_count = loaded_count;
    memset(g.guilds, 0, sizeof(g.guilds));
    memcpy(g.guilds, loaded_guilds, GUILD_LIMIT * sizeof(*loaded_guilds));
    g.guild_count = loaded_guild_count;
    free(loaded);
    free(loaded_guilds);
    g.active_channel = find_channel_by_id(active_id);
    if (g.active_channel < 0)
        g.active_channel = find_channel_by_name("general", false);
    if (g.active_channel < 0) {
        for (int i = 0; i < g.channel_count; ++i) {
            if (!g.channels[i].direct) {
                g.active_channel = i;
                break;
            }
        }
    }
    if (g.active_channel < 0 && g.channel_count > 0)
        g.active_channel = 0;
    g.direct_mode = g.active_channel >= 0
                        ? g.channels[g.active_channel].direct
                        : false;
    for (int i = 0; i < g.channel_count; ++i) {
        if (!g.channels[i].voice && !backend_load_messages(i, NULL))
            return false;
    }
    return true;
}

 bool backend_load_preferences(void)
{
    cJSON *root = p2p_request(&g.backend, "GET", "/api/me", NULL);
    if (!root)
        return false;
    const cJSON *presence =
        cJSON_GetObjectItemCaseSensitive(root, "presence");
    const cJSON *notifications =
        cJSON_GetObjectItemCaseSensitive(root, "notificationsEnabled");
    if (!cJSON_IsString(presence) || !cJSON_IsBool(notifications)) {
        cJSON_Delete(root);
        snprintf(g.backend.error, sizeof(g.backend.error),
                 "Local chat data returned invalid preferences.");
        return false;
    }
    g.presence = strcmp(presence->valuestring, "dnd") == 0 ||
                         strcmp(presence->valuestring, "busy") == 0
                     ? 1
                     : strcmp(presence->valuestring, "idle") == 0 ||
                               strcmp(presence->valuestring, "away") == 0
                           ? 2
                           : 0;
    g.notifications_enabled = cJSON_IsTrue(notifications);
    cJSON_Delete(root);
    return true;
}

 bool backend_load_account(void)
{
    cJSON *root = p2p_request(&g.backend, "GET", "/api/me", NULL);
    if (!root)
        return false;
    const cJSON *user = root;
    const cJSON *nested = cJSON_GetObjectItemCaseSensitive(root, "user");
    if (cJSON_IsObject(nested))
        user = nested;
    char display_name[sizeof(g.account_display_name)];
    int user_id = json_number(user, "id");
    if (user_id < 1 ||
        !copy_json_text(display_name, sizeof(display_name), user,
                        "displayName")) {
        cJSON_Delete(root);
        if (g.backend.error[0] == '\0')
            snprintf(g.backend.error, sizeof(g.backend.error),
                     "Local chat data returned an invalid account.");
        return false;
    }
    g.current_user_id = user_id;
    snprintf(g.account_display_name, sizeof(g.account_display_name), "%s",
             display_name);
    cJSON_Delete(root);
    return true;
}

 bool backend_load_activity(void)
{
    cJSON *root =
        p2p_request(&g.backend, "GET", "/api/activity", NULL);
    cJSON *items = root
                       ? cJSON_GetObjectItemCaseSensitive(root, "activity")
                       : NULL;
    int count = cJSON_IsArray(items) ? cJSON_GetArraySize(items) : -1;
    if (count < 0) {
        cJSON_Delete(root);
        if (g.backend.error[0] == '\0')
            snprintf(g.backend.error, sizeof(g.backend.error),
                     "Local chat data returned an invalid activity list.");
        return false;
    }
    if (count > CHANNEL_LIMIT)
        count = CHANNEL_LIMIT;
    memset(g_activity_contexts, 0, sizeof(g_activity_contexts));
    g_activity_count = 0;
    for (int i = 0; i < count; ++i) {
        const cJSON *item = cJSON_GetArrayItem(items, i);
        ActivityContext *context = &g_activity_contexts[g_activity_count];
        int channel_id = json_number(item, "channelId");
        int channel_index = find_channel_by_id(channel_id);
        if (channel_index < 0)
            continue;
        char actor[48];
        char detail[160];
        char text[160];
        char time[24];
        if (!copy_json_text(actor, sizeof(actor), item, "actorName")) {
            cJSON_Delete(root);
            snprintf(g.backend.error, sizeof(g.backend.error),
                     "Local chat data returned an invalid activity item.");
            return false;
        }
        if (!copy_json_text(detail, sizeof(detail), item, "detail"))
            detail[0] = '\0';
        if (!copy_json_text(text, sizeof(text), item, "text"))
            text[0] = '\0';
        if (!copy_json_text(time, sizeof(time), item, "time"))
            snprintf(time, sizeof(time), "Recent");
        context->channel_index = channel_index;
        if (detail[0])
            snprintf(context->title, sizeof(context->title), "%s · %s",
                     actor, detail);
        else
            snprintf(context->title, sizeof(context->title), "%s", actor);
        snprintf(context->detail, sizeof(context->detail), "%s", text);
        snprintf(context->time, sizeof(context->time), "%s", time);
        ++g_activity_count;
    }
    cJSON_Delete(root);
    return true;
}

 bool backend_load_workspace(void)
{
    return backend_load_account() && backend_load_friends() &&
           backend_load_blocked() && backend_load_channels() &&
           backend_load_preferences() &&
           backend_load_activity();
}

 bool backend_update_preferences(void)
{
    if (!g.backend.ready)
        return true;
    static const char *const presence[] = {"online", "dnd", "idle"};
    cJSON *body = cJSON_CreateObject();
    if (!body)
        return false;
    cJSON_AddStringToObject(body, "presence", presence[g.presence]);
    cJSON_AddBoolToObject(body, "notificationsEnabled",
                          g.notifications_enabled);
    cJSON *result = p2p_request(
        &g.backend, "PATCH", "/api/me", body);
    cJSON_Delete(body);
    if (!result)
        return false;
    cJSON_Delete(result);
    return true;
}

static bool backend_load_friend_user(const cJSON *user, int request_id,
                                     FriendEntry *entry)
{
    if (!cJSON_IsObject(user) || !entry)
        return false;
    entry->request_id = request_id;
    entry->user_id = json_number(user, "id");
    if (entry->user_id < 1 ||
        !copy_json_text(entry->name, sizeof(entry->name), user,
                        "displayName"))
        return false;
    if (!copy_json_text(entry->username, sizeof(entry->username), user,
                        "username"))
        entry->username[0] = '\0';
    if (!copy_json_text(entry->presence, sizeof(entry->presence), user,
                        "presence"))
        snprintf(entry->presence, sizeof(entry->presence), "offline");
    return true;
}

 bool backend_load_friends(void)
{
    if (!g.backend.ready)
        return false;
    cJSON *root =
        p2p_request(&g.backend, "GET", "/api/friends", NULL);
    const cJSON *friends =
        root ? cJSON_GetObjectItemCaseSensitive(root, "friends") : NULL;
    const cJSON *incoming =
        root ? cJSON_GetObjectItemCaseSensitive(root, "incoming") : NULL;
    const cJSON *outgoing =
        root ? cJSON_GetObjectItemCaseSensitive(root, "outgoing") : NULL;
    if (!cJSON_IsArray(friends) || !cJSON_IsArray(incoming) ||
        !cJSON_IsArray(outgoing)) {
        cJSON_Delete(root);
        if (g.backend.error[0] == '\0')
            snprintf(g.backend.error, sizeof(g.backend.error),
                     "Local chat data returned an invalid friend list.");
        return false;
    }
    g.friend_count = 0;
    g.incoming_count = 0;
    g.outgoing_count = 0;
    int count = cJSON_GetArraySize(friends);

    for (int pass = 0; pass < 2; ++pass)
        for (int i = 0; i < count && g.friend_count < FRIEND_LIMIT; ++i) {
            const cJSON *user = cJSON_GetArrayItem(friends, i);
            const cJSON *presence =
                cJSON_GetObjectItemCaseSensitive(user, "presence");
            bool online = cJSON_IsString(presence) &&
                          strcmp(presence->valuestring, "offline") != 0;
            if (online == (pass == 0) &&
                backend_load_friend_user(user, 0, &g.friends[g.friend_count]))
                ++g.friend_count;
        }
    count = cJSON_GetArraySize(incoming);
    for (int i = 0; i < count && g.incoming_count < REQUEST_LIMIT; ++i) {
        const cJSON *item = cJSON_GetArrayItem(incoming, i);
        int request_id = json_number(item, "id");
        const cJSON *user = cJSON_GetObjectItemCaseSensitive(item, "user");
        if (request_id > 0 &&
            backend_load_friend_user(user, request_id,
                                     &g.incoming[g.incoming_count]))
            ++g.incoming_count;
    }
    count = cJSON_GetArraySize(outgoing);
    for (int i = 0; i < count && g.outgoing_count < REQUEST_LIMIT; ++i) {
        const cJSON *item = cJSON_GetArrayItem(outgoing, i);
        int request_id = json_number(item, "id");
        const cJSON *user = cJSON_GetObjectItemCaseSensitive(item, "user");
        if (request_id > 0 &&
            backend_load_friend_user(user, request_id,
                                     &g.outgoing[g.outgoing_count]))
            ++g.outgoing_count;
    }
    cJSON_Delete(root);
    return true;
}

 bool backend_load_blocked(void)
{
    if (!g.backend.ready)
        return false;
    cJSON *root = p2p_request(&g.backend, "GET", "/api/blocks", NULL);
    const cJSON *blocked =
        root ? cJSON_GetObjectItemCaseSensitive(root, "blocked") : NULL;
    if (!cJSON_IsArray(blocked)) {
        cJSON_Delete(root);
        if (g.backend.error[0] == '\0')
            snprintf(g.backend.error, sizeof(g.backend.error),
                     "Local chat data returned an invalid block list.");
        return false;
    }
    g.blocked_count = 0;
    int count = cJSON_GetArraySize(blocked);
    for (int i = 0; i < count && g.blocked_count < BLOCKED_LIMIT; ++i) {
        const cJSON *item = cJSON_GetArrayItem(blocked, i);
        int user_id = json_number(item, "id");
        if (user_id < 1)
            continue;
        BlockedEntry *entry = &g.blocked[g.blocked_count];
        memset(entry, 0, sizeof(*entry));
        entry->user_id = user_id;
        if (!copy_json_text(entry->name, sizeof(entry->name), item,
                            "displayName"))
            snprintf(entry->name, sizeof(entry->name), "Blocked user");
        if (!copy_json_text(entry->username, sizeof(entry->username), item,
                            "username"))
            entry->username[0] = '\0';
        ++g.blocked_count;
    }
    cJSON_Delete(root);
    return true;
}

 void backend_poll_gateway_and_voice(void)
{
    if (!g.backend.ready)
        return;

    bool voice_refresh_needed = false;
    bool active_room_reload = false;
    bool channels_dirty = false;
    bool friends_dirty = false;
    bool members_dirty = false;
    bool force_active_rebuild = false;
    int active_id =
        g.active_channel >= 0 && g.active_channel < g.channel_count
            ? g.channels[g.active_channel].id
            : 0;

    int p2p_flags = p2p_poll(&g.backend);
    if (g.rtc)
        p2p_pump_voice(&g.backend, g.rtc);

    if (p2p_flags & (P2P_EVENT_CHANNELS | P2P_EVENT_PRESENCE)) {
        if (backend_load_channels()) {
            channels_dirty = true;
            members_dirty = true;
            update_header();
            if (g.active_channel >= 0 &&
                g.active_channel < g.channel_count &&
                !g.channels[g.active_channel].voice)
                force_active_rebuild = true;
        }
        if ((p2p_flags & P2P_EVENT_PRESENCE) && backend_load_friends()) {
            friends_dirty = true;
            rebuild_friends_list();
        }
    }
    if (p2p_flags & P2P_EVENT_MESSAGES) {
        if (g.active_channel >= 0 && g.active_channel < g.channel_count &&
            !g.channels[g.active_channel].voice)
            active_room_reload = true;
        if (g.current_page == CHAT_PAGE_ACTIVITY) {
            if (backend_load_activity())
                populate_activity_list();
        }
    }
    if (p2p_flags & P2P_EVENT_VOICE) {
        if (g.in_voice && g.voice_channel_id > 0)
            voice_refresh_needed = true;
    }
    if (p2p_flags & P2P_EVENT_DECLINED) {
        ringtone_stop();
        if (s_call_sheet && aroma_bottom_sheet_is_open(s_call_sheet)) {
            aroma_bottom_sheet_hide(s_call_sheet);
            set_status("Call cancelled");
        }
        if (g.in_voice) {
            (void)backend_leave_voice();
            if (g.current_page == CHAT_PAGE_VOICE)
                return_to_conversation();
            set_status("Call declined");
        }
    }
    if (p2p_flags & P2P_EVENT_CALL) {
        char caller[64];
        if (p2p_take_call(caller, sizeof(caller))) {
            char notice[128];
            snprintf(notice, sizeof(notice), "%s is calling", caller);
            set_status(notice);
            notify_desktop("Incoming call", notice);
            s_call_channel = p2p_call_channel();
            if (s_call_sheet && !s_locked) {
                aroma_bottom_sheet_set_title(s_call_sheet, notice);
                open_sheet(s_call_sheet);
                ringtone_start();
            }
        }
    }
    if (s_request_sheet && !s_locked &&
        !aroma_bottom_sheet_is_open(s_request_sheet) &&
        !(s_call_sheet && aroma_bottom_sheet_is_open(s_call_sheet))) {
        char from[64];
        if (p2p_take_friend_request(&s_request_id, from, sizeof(from))) {
            char notice[128];
            snprintf(notice, sizeof(notice), "%s wants to be your friend", from);
            set_status(notice);
            notify_desktop("Friend request", notice);
            aroma_bottom_sheet_set_title(s_request_sheet, notice);
            open_sheet(s_request_sheet);
        }
    }
    if (p2p_flags & P2P_EVENT_FRIENDS) {
        (void)refresh_friends();
        if (g.active_channel < 0) {
            update_header();
            update_composer_placeholder();
            rebuild_messages();
        }
        int friend_id;
        while ((friend_id = p2p_take_new_friend()) > 0) {

            if (g.current_page != CHAT_PAGE_VOICE) {
                FriendActionContext context = {0};
                context.user_id = friend_id;
                close_sheets();
                (void)on_friend_message(NULL, &context);
            } else if (backend_load_channels()) {
                rebuild_channels();
            }
        }
    }
    if (p2p_flags & P2P_EVENT_MENTION) {
        int channel_id = 0;
        char sender[64], text[160];
        if (p2p_take_mention(&channel_id, sender, sizeof(sender), text,
                             sizeof(text))) {
            char notice[128];
            snprintf(notice, sizeof(notice), "%.40s mentioned you", sender);
            set_status(notice);
            notify_desktop(notice, text);
            bool viewing =
                channel_id == active_id &&
                (g.current_page == CHAT_PAGE_ROOMS ||
                 g.current_page == CHAT_PAGE_DIRECT_MESSAGES);
            if (!viewing && s_mention_banner &&
                g.current_page != CHAT_PAGE_VOICE) {
                s_mention_channel = channel_id;
                aroma_button_set_label(s_mention_banner, notice);
                aroma_node_set_hidden(s_mention_banner, false);
            }
        }
    }
    if (p2p_flags & P2P_EVENT_TYPING) {
        int typing_channel = 0;
        char typing_name[64];
        if (p2p_take_typing(&typing_channel, typing_name,
                            sizeof(typing_name)) &&
            typing_channel == active_id && active_id > 0 &&
            typing_name[0]) {
            bool was_empty = g.typing_banner[0] == '\0';
            snprintf(g.typing_banner, sizeof(g.typing_banner),
                     "%s is typing…", typing_name);
            g.typing_banner_until = time(NULL) + 4;
            if (g.typing_label)
                aroma_label_set_text(g.typing_label, "");
            if (was_empty)
                force_active_rebuild = true;
        }
    }

    if (g.rtc) {
        AromaRtcEvent ev;
        while (aroma_webrtc_poll_event(g.rtc, &ev)) {
            switch (ev.type) {
            case AROMA_RTC_EV_GATEWAY_READY:
                if (g.current_page == CHAT_PAGE_ROOMS ||
                    g.current_page == CHAT_PAGE_DIRECT_MESSAGES) {
                    set_status("Connected · peer-to-peer");
                }
                break;
            case AROMA_RTC_EV_MESSAGE_CREATE:
            case AROMA_RTC_EV_MESSAGE_UPDATE:
            case AROMA_RTC_EV_MESSAGE_DELETE:
                if (ev.channel_id == active_id && active_id > 0) {
                    active_room_reload = true;
                    g.typing_banner[0] = '\0';
                    g.typing_banner_until = 0;
                } else if (ev.type == AROMA_RTC_EV_MESSAGE_CREATE) {
                    int idx = find_channel_by_id(ev.channel_id);
                    if (idx >= 0) {
                        ++g.channels[idx].unread_count;
                        channels_dirty = true;
                    }
                }
                break;
            case AROMA_RTC_EV_TYPING_START:
                if (ev.channel_id == active_id &&
                    ev.user_id != g.current_user_id && ev.text[0]) {
                    bool was_empty = g.typing_banner[0] == '\0';
                    snprintf(g.typing_banner, sizeof(g.typing_banner),
                             "%.72s is typing…", ev.text);
                    g.typing_banner_until = time(NULL) + 4;
                    if (g.typing_label)
                        aroma_label_set_text(g.typing_label, "");
                    if (was_empty)
                        force_active_rebuild = true;
                }
                break;
            case AROMA_RTC_EV_PRESENCE_UPDATE:
                members_dirty = true;
                if (backend_load_friends()) {
                    friends_dirty = true;
                    rebuild_friends_list();
                }
                break;
            case AROMA_RTC_EV_CHANNEL_UPDATE:
                if (backend_load_channels()) {
                    channels_dirty = true;
                    update_header();
                }
                break;
            case AROMA_RTC_EV_VOICE_STATE_UPDATE:
                if (g.in_voice &&
                    (ev.channel_id == g.voice_channel_id ||
                     ev.guild_id == g.voice_channel_id)) {
                    voice_refresh_needed = true;
                }
                break;
            case AROMA_RTC_EV_PEER_STATE:
            case AROMA_RTC_EV_SIGNAL_RECEIVED:
                ++g.voice_signal_count;
                break;
            default:
                break;
            }
        }
    }

#ifdef __ANDROID__
    poll_mic_permission();
#endif
    poll_file();
    poll_forward();
    viewer_poll();
    if (g.current_page == CHAT_PAGE_ROOMS ||
        g.current_page == CHAT_PAGE_DIRECT_MESSAGES)
        poll_message_downloads();
    games_tick();
    poll_voice();
    if (voice_note_full())
        (void)on_mic_clicked(NULL, NULL);
    {
        static int last_pct = -1;
        static bool last_up = false;
        int pct = 0, done = 0, total = 0;
        bool is_up = false;
        bool moving = p2p_transfer_progress(&pct, &done, &total, &is_up);
        if (g.xfer_bar) {
            aroma_node_set_hidden(g.xfer_bar, !moving);
            if (moving)
                aroma_progressbar_set_progress(g.xfer_bar, pct / 100.0f);
        }
        if (moving) {
            if (pct != last_pct || is_up != last_up) {
                char msg[96];
                snprintf(msg, sizeof(msg), "%s… %d%% (%d/%d KB)",
                         is_up ? "Uploading" : "Downloading",
                         pct, done / 1024, total / 1024);
                set_status(msg);
                last_pct = pct;
                last_up = is_up;
                aroma_ui_request_redraw(NULL);
            }
        } else {
            if (last_pct >= 0)
                aroma_ui_request_redraw(NULL); /* clears the bar */
            last_pct = -1;
        }
    }
    if (s_typing_bubble_label &&
        (g.typing_banner[0] ||
         (g.active_channel >= 0 && g.active_channel < CHANNEL_LIMIT &&
          g_typing_in_channel[g.active_channel]))) {
        static const char *const frames[] = {"typing.", "typing..", "typing..."};
        static int last_frame = -1;
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        int frame = (int)((ts.tv_sec * 1000 + ts.tv_nsec / 1000000) / 350 % 3);
        if (frame != last_frame) {
            aroma_label_set_text(s_typing_bubble_label, frames[frame]);
            aroma_ui_request_redraw(NULL);
            last_frame = frame;
        }
    }
    if (g.typing_banner[0] && time(NULL) >= g.typing_banner_until) {
        g.typing_banner[0] = '\0';
        if (g.typing_label)
            aroma_label_set_text(g.typing_label, "");
        force_active_rebuild = true;
    }
    bool on_conv_page = g.current_page == CHAT_PAGE_ROOMS ||
                        g.current_page == CHAT_PAGE_DIRECT_MESSAGES;
    if (force_active_rebuild && g.active_channel >= 0 &&
        g.active_channel < g.channel_count &&
        !g.channels[g.active_channel].voice) {
        if (on_conv_page) {
            rebuild_messages();
            if (!s_history.pinned)
                (void)backend_mark_read(g.active_channel);
        }
        active_room_reload = false;
    }
    if (active_room_reload && g.active_channel >= 0 &&
        !g.channels[g.active_channel].voice) {
        bool changed = false;
        if (backend_load_messages(g.active_channel, &changed) && changed) {
            if (on_conv_page) {
                rebuild_messages();
                if (!s_history.pinned)
                    (void)backend_mark_read(g.active_channel);
            }
            channels_dirty = true;
        }
    }
    if (channels_dirty || friends_dirty)
        rebuild_channels();
    if (members_dirty)
        rebuild_members_panel();

    if (g.in_voice && g.current_page == CHAT_PAGE_VOICE) {
        pump_voice_video_frames();
        if (voice_refresh_needed) {
            populate_voice_page();
            update_voice_controls();
        } else {
            uint64_t now_ms = monotonic_ms();
            if (now_ms - g.voice_stats_last_ms >= 100) {
                g.voice_stats_last_ms = now_ms;
                update_voice_live_metrics();
            }
        }
    }
}

 void backend_poll_active_room(void)
{
    static int s_fail_streak;
    bool on_conv_page = g.current_page == CHAT_PAGE_ROOMS ||
                        g.current_page == CHAT_PAGE_DIRECT_MESSAGES;
    if (!on_conv_page)
        return;
    time_t now = time(NULL);
    int interval = 2;
    if (g.rtc) {
        AromaRtcStats stats;
        if (aroma_webrtc_get_stats(g.rtc, &stats) && stats.gateway_connected)
            interval = 15;
    }
    if (s_fail_streak > 0) {
        int backoff = interval * (1 << (s_fail_streak > 3 ? 3 : s_fail_streak));
        if (backoff > 30) backoff = 30;
        interval = backoff;
    }
    if (!g.backend.ready || g.active_channel < 0 ||
        g.active_channel >= g.channel_count ||
        now - g.backend_last_poll < interval)
        return;
    g.backend_last_poll = now;
    ChatChannel *channel = &g.channels[g.active_channel];
    if (channel->voice)
        return;
    bool changed = false;
    if (!backend_load_messages(g.active_channel, &changed)) {
        if (s_fail_streak == 0)
            show_backend_error("Sync failed");
        if (s_fail_streak < 5)
            s_fail_streak++;
        return;
    }
    s_fail_streak = 0;
    if (changed) {
        rebuild_messages();
        if (!s_history.pinned)
            (void)backend_mark_read(g.active_channel);
    }
}

 void page_history(void)
{
    static int last_y;
    static uint64_t since;
    if (!g.backend.ready || !g.messages || !s_history.count ||
        g.active_channel < 0 || g.active_channel >= g.channel_count ||
        g.channels[g.active_channel].id != s_history.channel_id)
        return;
    int y = 0;
    aroma_container_get_scroll(g.messages, NULL, &y);
    uint64_t now = monotonic_ms();

    if (y != last_y || now - since < 200) {
        if (y != last_y)
            since = now;
        last_y = y;
        return;
    }
    since = now;
    if (y <= dp(HISTORY_EDGE_PX) && s_history.has_older)
        s_history.shift = -HISTORY_STEP;
    else if (s_history.pinned && history_at_bottom() && s_history.has_newer)
        s_history.shift = HISTORY_STEP;
    else {
        if (s_history.pinned && history_at_bottom())
            s_history.pinned = false;
        return;
    }
    s_history.pinned = true;
    if (backend_load_messages(g.active_channel, NULL))
        rebuild_messages();
}
