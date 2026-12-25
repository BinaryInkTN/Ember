#include "app_state.h"

static struct { int channel, message, index; bool save, active; } s_file;


static void open_file(const char *path)
{
    static const char *safe[] = {"png", "jpg", "jpeg", "gif", "webp", "pdf", "txt",
                                 "mp3", "ogg", "wav", "mp4", "webm"};
    const char *dot = strrchr(path, '.');
    bool ok = false;
    for (size_t i = 0; dot && i < sizeof(safe) / sizeof(safe[0]); ++i)
        ok = ok || strcasecmp(dot + 1, safe[i]) == 0;
    if (!ok) {
        set_status("Use Save for this file type.");
        return;
    }
#if defined(__ANDROID__)
    (void)path;
    set_status("Use Save to export this file.");
#elif defined(_WIN32)
    {
        char native[MAX_PATH * 4];
        snprintf(native, sizeof(native), "%s", path);
        for (char *p = native; *p; ++p)
            if (*p == '/')
                *p = '\\';
        ShellExecuteA(NULL, "open", native, NULL, NULL, SW_SHOWNORMAL);
    }
    set_status("Opening file");
#elif !defined(__EMSCRIPTEN__)
    pid_t pid = fork();
    if (pid == 0) {
        if (fork() == 0)
            execlp("xdg-open", "xdg-open", path, (char *)NULL);
        _exit(0);
    }
    if (pid > 0)
        waitpid(pid, NULL, 0);
    set_status("Opening file");
#endif
}

 void save_file(const char *path)
{
    const char *name = strrchr(path, '/');
#ifdef _WIN32
    const char *bs = strrchr(path, '\\');
    if (bs && (!name || bs > name))
        name = bs;
#endif
    name = name ? name + 1 : path;
    while ((*name >= '0' && *name <= '9') || *name == '_')
        ++name;
    char *target = NULL;
    if (aroma_file_dialog_save("Save file", NULL, name, &target) != AROMA_FILE_DIALOG_OK)
        return;
    FILE *in = fopen(path, "rb"), *out = in ? fopen(target, "wb") : NULL;
    bool ok = out != NULL;
    char buf[8192];
    size_t n;
    while (ok && (n = fread(buf, 1, sizeof(buf), in)) > 0)
        ok = fwrite(buf, 1, n, out) == n;
    if (out && fclose(out))
        ok = false;
    if (in)
        fclose(in);
    aroma_file_dialog_free(target);
    set_status(ok ? "File saved" : "Could not save the file.");
}


 void poll_file(void)
{
#ifdef __ANDROID__
    poll_android_document();
    poll_qr_photo();
#endif
    if (!s_file.active)
        return;
    char path[1024];
    int state = p2p_attachment(s_file.channel, s_file.message, s_file.index,
                               path, sizeof(path));
    if (state == 0) {
        int pct = 0, done = 0, total = 0;
        bool is_up = false;
        if (p2p_transfer_progress(&pct, &done, &total, &is_up)) {
            char msg[96];
            snprintf(msg, sizeof(msg), "%s… %d%% (%d/%d KB)",
                     is_up ? "Uploading" : "Downloading",
                     pct, done / 1024, total / 1024);
            set_status(msg);
        }
        return;
    }
    s_file.active = false;
    if (state < 0)
        set_status("File unavailable. The sender must be online.");
    else if (s_file.save)
        save_file(path);
    else
        open_file(path);
}

 bool on_file_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    intptr_t key = (intptr_t)user_data;
    if (s_file.active || g.active_channel < 0 || g.active_channel >= g.channel_count)
        return true;
    s_file.channel = g.channels[g.active_channel].id;
    s_file.message = (int)(key / 32);
    s_file.index = (int)(key % 32) / 2;
    s_file.save = key & 1;
    s_file.active = true;
    set_status("Getting file…");
    poll_file();
    return true;
}

#define ICON_PLAY "\xee\x80\xb7"
#define ICON_STOP "\xee\x81\x87"


static struct {
    int channel, message, total, seek;
    uint64_t seek_at;
    AromaNode *button, *slider, *time;
    bool updating;
} s_play;
static struct { int id, ms; AromaNode *button, *slider, *time; } s_rows[MESSAGE_LIMIT];
static int s_row_count;
static time_t s_rec_started;

static uint64_t ui_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)(t.tv_nsec / 1000000);
}

static void show_time(AromaNode *label, int pos, int total)
{
    char text[32];
    int p = pos / 1000, t = (total + 500) / 1000;
    if (pos > 0)
        snprintf(text, sizeof(text), "%d:%02d / %d:%02d", p / 60, p % 60, t / 60, t % 60);
    else
        snprintf(text, sizeof(text), "%d:%02d", t / 60, t % 60);
    if (label)
        aroma_label_set_text(label, text);
}

static void show_position(int pos)
{
    if (s_play.slider) {
        s_play.updating = true;
        aroma_slider_set_value(s_play.slider, pos);
        s_play.updating = false;
        aroma_node_invalidate(s_play.slider);
    }
    show_time(s_play.time, pos, s_play.total);
    aroma_ui_request_redraw(NULL);
}

 void forget_voice_nodes(void)
{
    s_play.button = s_play.slider = s_play.time = NULL;
    s_row_count = 0;
    if (s_play.message && (g.active_channel < 0 || g.active_channel >= g.channel_count ||
                           g.channels[g.active_channel].id != s_play.channel)) {
        voice_note_halt();
        s_play.message = 0;
    }
}

 void stop_player(void)
{
    voice_note_halt();
    if (s_play.button)
        set_button_icon(s_play.button, ICON_PLAY, "Play voice message");
    show_position(0);
    s_play.message = 0;
}


static void select_player(int id)
{
    if (s_play.message == id)
        return;
    if (s_play.message)
        stop_player();
    s_play.channel = g.channels[g.active_channel].id;
    s_play.message = id;
    for (int i = 0; i < s_row_count; ++i)
        if (s_rows[i].id == id) {
            s_play.total = s_rows[i].ms;
            s_play.button = s_rows[i].button;
            s_play.slider = s_rows[i].slider;
            s_play.time = s_rows[i].time;
        }
}

 bool on_voice_play(AromaNode *node, void *user_data)
{
    (void)node;
    int id = (int)(intptr_t)user_data;
    if (s_play.message == id && (voice_note_playing() || s_play.seek_at)) {
        s_play.seek_at = 0;
        stop_player();
        return true;
    }
    select_player(id);
    s_play.seek = 0;
    s_play.seek_at = 1;
    return true;
}

static bool on_voice_seek(AromaNode *node, void *user_data)
{
    if (s_play.updating)
        return true;
    int value = aroma_slider_get_value(node);
    select_player((int)(intptr_t)user_data);
    s_play.seek = value;
    s_play.seek_at = ui_ms();
    return true;
}

 void add_voice_player(AromaNode *parent, int x, int y, int width, int id, int ms,
                             uint32_t color)
{
    bool current = s_play.message == id;
    void *key = (void *)(intptr_t)id;
    AromaNode *button = add_icon_button(
        parent, current ? ICON_STOP : ICON_PLAY, "Play voice message", x, y,
        44, on_voice_play, key, BUTTON_TYPE_TONAL);
    AromaNode *slider = aroma_slider_create(parent, x + 54, y + 4,
                                            width - 58, 24, 0, ms, 0);
    AromaNode *label = aroma_label_create(parent, "", x + 56, y + 28,
                                          LABEL_STYLE_LABEL_SMALL);
    if (label) {
        aroma_label_set_font(label, g.small_font);
        aroma_label_set_color(label, color);
    }
    show_time(label, 0, ms);
    if (slider) {
        aroma_slider_set_on_change(slider, on_voice_seek, key);
        aroma_slider_setup_events(slider, aroma_ui_request_redraw, NULL);
    }
    if (s_row_count < MESSAGE_LIMIT) {
        s_rows[s_row_count].id = id;
        s_rows[s_row_count].ms = ms;
        s_rows[s_row_count].button = button;
        s_rows[s_row_count].slider = slider;
        s_rows[s_row_count++].time = label;
    }
    if (current) {
        aroma_slider_set_value(slider, voice_note_position());
        s_play.button = button;
        s_play.slider = slider;
        s_play.time = label;
    }
}

 void poll_voice(void)
{
    static int last = -1;
    if (voice_note_recording()) {
        int secs = (int)(time(NULL) - s_rec_started);
        if (secs != last) {
            char text[64];
            snprintf(text, sizeof(text), "Recording 0:%02d / 0:30", secs);
            set_status(text);
            last = secs;
        }
    } else {
        last = -1;
    }
    if (!s_play.message)
        return;
    if (s_play.seek_at) {
        if (ui_ms() - s_play.seek_at < 200 && s_play.seek_at != 1)
            return;
        s_play.seek_at = 0;
        char *data = p2p_voice_data(s_play.channel, s_play.message);
        voice_note_play(data, s_play.seek);
        free(data);
        if (!voice_note_playing()) {
            stop_player();
            set_status("Could not play this voice message.");
        } else if (s_play.button) {
            set_button_icon(s_play.button, ICON_STOP, "Stop voice message");
        }
    } else if (!voice_note_playing()) {
        stop_player();
    } else {
        static int shown;
        int pos = voice_note_position();
        if (pos / 100 != shown) {
            shown = pos / 100;
            show_position(pos);
        }
    }
}


 bool on_mic_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (g.active_channel < 0 || g.active_channel >= g.channel_count ||
        g.channels[g.active_channel].voice || !g.backend.ready) {
        set_status("Pick a chat first.");
        return true;
    }
    if (!voice_note_recording()) {
#ifdef __ANDROID__
        if (!android_prepare_microphone(MIC_ACTION_VOICE_NOTE, 0))
            return true;
#endif
        if (voice_note_start()) {
            s_rec_started = time(NULL);
            set_button_icon(g.mic_button, AROMA_ICON_SEND, "Send voice message");
            set_status("Recording (30 s max). Tap again to send.");
        } else {
            set_status("Could not open the microphone.");
        }
        return true;
    }
    int ms = 0;
    char *data = voice_note_stop(&ms);
    set_button_icon(g.mic_button, AROMA_ICON_MIC, "Record voice message");
    if (!data) {
        set_status("Recording too short.");
        return true;
    }
    cJSON *body = cJSON_CreateObject();
    char label[48];
    int secs = (ms + 500) / 1000;
    snprintf(label, sizeof(label), "Voice message %d:%02d", secs / 60, secs % 60);
    cJSON_AddStringToObject(body, "content", label);
    cJSON_AddStringToObject(body, "voice", data);
    cJSON_AddNumberToObject(body, "voiceMs", ms);
    free(data);
    if (g.reply_target_id > 0 && g.reply_target_channel == g.active_channel)
        cJSON_AddNumberToObject(body, "replyToId", g.reply_target_id);
    char path[96];
    snprintf(path, sizeof(path), "/api/channels/%d/messages",
             g.channels[g.active_channel].id);
    cJSON *result = p2p_request(&g.backend, "POST", path, body);
    cJSON_Delete(body);
    if (!result) {
        show_backend_error("Voice message not sent");
        return true;
    }
    cJSON_Delete(result);
    clear_reply_target();
    s_history.channel_id = 0;
    if (backend_load_messages(g.active_channel, NULL))
        rebuild_messages();
    set_status("Voice message sent");
    return true;
}

 bool on_send_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (!g.composer || !g.send_button)
        return true;
    if (g.active_channel < 0 || g.active_channel >= g.channel_count) {
        set_status("Pick a chat before sending a message.");
        return true;
    }
    ChatChannel *channel = &g.channels[g.active_channel];
    if (channel->voice) {
        set_status("Voice channels do not accept text messages.");
        return true;
    }
    const char *text = aroma_textbox_get_text(g.composer);
    bool empty = !text || strspn(text, " \t\r\n") == strlen(text);
    if (empty && (g.pending_attachment_count == 0 || !g.backend.ready)) {
        set_status("Write a message before sending.");
        return true;
    }
    if (g.backend.ready) {
        cJSON *body = cJSON_CreateObject();
        if (!body) {
            set_status("Could not prepare the message request.");
            return true;
        }
        cJSON_AddStringToObject(body, "content", empty ? "" : text);
        if (g.pending_attachment_count > 0) {
            cJSON *ids = cJSON_CreateArray();
            if (!ids) {
                cJSON_Delete(body);
                set_status("Could not prepare the attachment request.");
                return true;
            }
            for (int i = 0; i < g.pending_attachment_count; ++i)
                cJSON_AddItemToArray(ids,
                                     cJSON_CreateNumber(g.pending_attachment_ids[i]));
            cJSON_AddItemToObject(body, "attachmentIds", ids);
        }
        if (g.reply_target_id > 0 && g.reply_target_channel == g.active_channel) {
            cJSON_AddNumberToObject(body, "replyToId", g.reply_target_id);
        }
        char path[96];
        snprintf(path, sizeof(path), "/api/channels/%d/messages", channel->id);
        if (g.pending_attachment_count > 1) {
            char sending_msg[64];
            snprintf(sending_msg, sizeof(sending_msg), "Sending %d files…",
                     g.pending_attachment_count);
            set_status(sending_msg);
        } else {
            set_status("Sending…");
        }
        aroma_ui_request_redraw(NULL);
        cJSON *result = p2p_request(&g.backend, "POST", path, body);
        cJSON_Delete(body);
        if (!result) {
            show_backend_error("Message not sent");
            return true;
        }
        cJSON_Delete(result);
        g.pending_attachment_count = 0;
        rebuild_attach_queue();
        clear_reply_target();
        s_history.channel_id = 0;
        if (!backend_load_messages(g.active_channel, NULL)) {
            show_backend_error("Message sent, but refresh failed");
            return true;
        }
        (void)backend_mark_read(g.active_channel);
    } else {
        if (channel->message_count >= MESSAGE_LIMIT) {
            memmove(&channel->messages[0], &channel->messages[1],
                    sizeof(channel->messages[0]) * (MESSAGE_LIMIT - 1));
            --channel->message_count;
        }
        ChatMessage *message = &channel->messages[channel->message_count++];
        memset(message, 0, sizeof(*message));
        snprintf(message->name, sizeof(message->name), "You");
        snprintf(message->time, sizeof(message->time), "Now");
        snprintf(message->text, sizeof(message->text), "%s", text);

        message->id = channel->message_count > 1 ? message[-1].id + 1 : 1;
        message->sender_id = g.current_user_id > 0 ? g.current_user_id : 0;
        if (g.reply_target_id > 0 && g.reply_target_channel == g.active_channel) {
            message->reply_to_id = g.reply_target_id;
            snprintf(message->reply_to_name, sizeof(message->reply_to_name), "%s", g.reply_target_name);
            snprintf(message->reply_to_text, sizeof(message->reply_to_text), "%s", g.reply_target_preview);
        }
        g.pending_attachment_count = 0;
        rebuild_attach_queue();
        clear_reply_target();
    }
    aroma_textbox_set_text(g.composer, "");
    aroma_button_set_disabled(g.send_button, true);
    update_composer_placeholder();
    s_history.channel_id = 0;
    rebuild_messages();
    set_status("Message sent");
    return true;
}

 bool on_composer_changed(AromaNode *node, const char *text,
                                void *user_data)
{
    (void)node;
    (void)user_data;
    bool empty = !text || strspn(text, " \t\r\n") == strlen(text);
    bool voice_channel = g.active_channel >= 0 &&
                         g.active_channel < g.channel_count &&
                         g.channels[g.active_channel].voice;
    update_mention_suggestions(text);
    if (g.send_button)
        aroma_button_set_disabled(
            g.send_button,
            voice_channel ||
                (empty &&
                 (g.pending_attachment_count == 0 || !g.backend.ready)));
    if (!empty && g.backend.ready && !voice_channel &&
        g.active_channel >= 0 && g.active_channel < g.channel_count) {
        time_t now = time(NULL);
        if (now - g.typing_last_sent >= 4) {
            g.typing_last_sent = now;
            char path[96];
            snprintf(path, sizeof(path), "/api/channels/%d/typing",
                     g.channels[g.active_channel].id);
            cJSON *result =
                p2p_request(&g.backend, "POST", path, NULL);
            if (result)
                cJSON_Delete(result);
        }
    }
    return true;
}

 bool on_submit(AromaNode *node, const char *text, void *user_data)
{
    (void)node;
    (void)text;
    (void)user_data;
    return on_send_clicked(NULL, NULL);
}


 void on_close_attach(void *user_data)
{
    (void)user_data;
    if (g.attach_sheet)
        aroma_bottom_sheet_hide(g.attach_sheet);
}

static void on_clear_attachments_action(void *user_data)
{
    (void)user_data;
    g.pending_attachment_count = 0;
    rebuild_attach_queue();
    if (g.attach_sheet)
        aroma_bottom_sheet_hide(g.attach_sheet);
    update_composer_placeholder();
    if (g.composer && g.send_button)
        aroma_button_set_disabled(
            g.send_button,
            text_is_blank(aroma_textbox_get_text(g.composer)));
    set_status("Pending attachments cleared");
}

 bool on_clear_attachments_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    on_clear_attachments_action(NULL);
    return true;
}

static void on_upload_action(void *user_data)
{
    (void)user_data;
    (void)on_attach_submit(NULL, NULL, NULL);
}

 bool on_upload_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    on_upload_action(user_data);
    return true;
}

bool on_gallery_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (!g.backend.ready) {
        set_status("Finish setting up your profile first.");
        return true;
    }
    if (g.active_channel < 0 || g.active_channel >= g.channel_count ||
        g.channels[g.active_channel].voice) {
        set_status("Choose a text channel before sending a photo.");
        return true;
    }
    if (g.pending_attachment_count >= PENDING_ATTACHMENT_LIMIT) {
        set_status("You can attach up to 10 files per message.");
        return true;
    }
#ifdef __ANDROID__
    if (atomic_load_explicit(&s_android_picker_state, memory_order_acquire) !=
        PICKER_IDLE) {
        set_status("Choose a photo…");
        return true;
    }
    atomic_store_explicit(&s_android_picker_state, PICKER_OPEN,
                          memory_order_release);
    aroma_android_pick_image(on_android_document_picked);
    set_status("Opening gallery…");
    return true;
#else
    return on_attach_clicked(NULL, NULL);
#endif
}

bool on_camera_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (!g.backend.ready) {
        set_status("Finish setting up your profile first.");
        return true;
    }
    if (g.active_channel < 0 || g.active_channel >= g.channel_count ||
        g.channels[g.active_channel].voice) {
        set_status("Choose a text channel before taking a photo.");
        return true;
    }
    if (g.pending_attachment_count >= PENDING_ATTACHMENT_LIMIT) {
        set_status("You can attach up to 10 files per message.");
        return true;
    }
#ifdef __ANDROID__
    if (atomic_load_explicit(&s_android_picker_state, memory_order_acquire) !=
        PICKER_IDLE) {
        set_status("Opening camera…");
        return true;
    }
    atomic_store_explicit(&s_android_picker_state, PICKER_OPEN,
                          memory_order_release);
    aroma_android_capture_photo(on_android_document_picked);
    set_status("Opening camera…");
    return true;
#else
    return on_attach_clicked(NULL, NULL);
#endif
}

 bool on_attach_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (!g.attach_sheet || !g.attach_path)
        return true;
    if (!g.backend.ready) {
        set_status("Finish setting up your profile first.");
        return true;
    }
    if (g.active_channel < 0 || g.active_channel >= g.channel_count ||
        g.channels[g.active_channel].voice) {
        set_status("Choose a text channel before attaching a file.");
        return true;
    }
    if (g.pending_attachment_count >= PENDING_ATTACHMENT_LIMIT) {
        set_status("You can attach up to 10 files per message.");
        return true;
    }
#ifdef __ANDROID__
    if (atomic_load_explicit(&s_android_picker_state, memory_order_acquire) !=
        PICKER_IDLE) {
        set_status("Choose a file to attach…");
        return true;
    }
    atomic_store_explicit(&s_android_picker_state, PICKER_OPEN,
                          memory_order_release);
    aroma_android_open_document("*/*", on_android_document_picked);
    set_status("Choose a file to attach…");
    return true;
#endif
    if (aroma_file_dialog_available()) {
        char *path = NULL;
        if (aroma_file_dialog_open("Attach a file", NULL, NULL, &path) ==
            AROMA_FILE_DIALOG_OK) {
            int before = g.pending_attachment_count;
            (void)on_attach_submit(NULL, path, NULL);
            if (g.pending_attachment_count == before)
                set_status("Could not attach that file.");
            aroma_file_dialog_free(path);
        }
        return true;
    }
    aroma_textbox_set_text(g.attach_path, "");
    aroma_textbox_set_error(g.attach_path, false, NULL);
    aroma_bottom_sheet_set_message(
        g.attach_sheet,
        "Enter a file path to upload.");
    open_sheet(g.attach_sheet);
    return true;
}

static bool is_image_ext(const char *path)
{
    if (!path)
        return false;
    const char *dot = strrchr(path, '.');
    if (!dot)
        return false;
    return !strcasecmp(dot, ".png") || !strcasecmp(dot, ".jpg") ||
           !strcasecmp(dot, ".jpeg") || !strcasecmp(dot, ".webp") ||
           !strcasecmp(dot, ".gif") || !strcasecmp(dot, ".bmp");
}

 bool on_attach_submit(AromaNode *node, const char *text,
                             void *user_data)
{
    (void)node;
    (void)user_data;
    if (!g.attach_path)
        return true;
    const char *path = text ? text : aroma_textbox_get_text(g.attach_path);
    if (text_is_blank(path)) {
        aroma_textbox_set_error(g.attach_path, true,
                                "Enter a file path to upload.");
        return true;
    }
    if (!g.backend.ready) {
        aroma_textbox_set_error(g.attach_path, true,
                                "Finish setting up your profile first.");
        return true;
    }
    if (g.active_channel < 0 || g.active_channel >= g.channel_count ||
        g.channels[g.active_channel].voice) {
        aroma_textbox_set_error(g.attach_path, true,
                                "Choose a text channel first.");
        return true;
    }
    if (g.pending_attachment_count >= PENDING_ATTACHMENT_LIMIT) {
        aroma_textbox_set_error(g.attach_path, true,
                                "You can attach up to 10 files per message.");
        return true;
    }
    char upload_path[1024];
    upload_path[0] = '\0';
    if (is_image_ext(path))
        android_optimize_image(path, upload_path, sizeof(upload_path));
    else
        snprintf(upload_path, sizeof(upload_path), "%s", path);
    const char *final_path = upload_path[0] ? upload_path : path;
    cJSON *result = p2p_upload_file(&g.backend, final_path);
    if (!result) {
        aroma_textbox_set_error(g.attach_path, true,
                                p2p_error(&g.backend));
        const char *error = p2p_error(&g.backend);
        set_status(error[0] ? error : "Attachment upload failed");
        return true;
    }
    int attachment_id = json_number(result, "id");
    char filename[96] = "";
    copy_json_text(filename, sizeof(filename), result, "filename");
    cJSON_Delete(result);
    if (attachment_id < 1) {
        aroma_textbox_set_error(g.attach_path, true,
                                "The service returned an invalid attachment.");
        return true;
    }
    int idx = g.pending_attachment_count++;
    g.pending_attachment_ids[idx] = attachment_id;
    snprintf(g.pending_attachment_paths[idx],
             sizeof(g.pending_attachment_paths[idx]), "%s", final_path);
    rebuild_attach_queue();
    aroma_textbox_set_error(g.attach_path, false, NULL);
    aroma_textbox_set_text(g.attach_path, "");
    if (g.attach_sheet)
        aroma_bottom_sheet_hide(g.attach_sheet);
    update_composer_placeholder();
    if (g.send_button)
        aroma_button_set_disabled(g.send_button, false);
    char status[160];
    if (filename[0])
        snprintf(status, sizeof(status), "Attached %s · %d file%s ready",
                 filename, g.pending_attachment_count,
                 g.pending_attachment_count == 1 ? "" : "s");
    else
        snprintf(status, sizeof(status), "%d file%s attached",
                 g.pending_attachment_count,
                 g.pending_attachment_count == 1 ? "" : "s");
    set_status(status);
    return true;
}

static bool on_remove_pending_attachment(AromaNode *node, void *user_data)
{
    (void)node;
    int idx = (int)(intptr_t)user_data;
    if (idx < 0 || idx >= g.pending_attachment_count)
        return true;
    for (int i = idx; i + 1 < g.pending_attachment_count; ++i) {
        g.pending_attachment_ids[i] = g.pending_attachment_ids[i + 1];
        memcpy(g.pending_attachment_paths[i],
               g.pending_attachment_paths[i + 1],
               sizeof(g.pending_attachment_paths[i]));
    }
    --g.pending_attachment_count;
    rebuild_attach_queue();
    update_composer_placeholder();
    if (g.send_button && g.composer) {
        const char *text = aroma_textbox_get_text(g.composer);
        bool empty = !text || strspn(text, " \t\r\n") == strlen(text);
        aroma_button_set_disabled(
            g.send_button, empty && g.pending_attachment_count == 0);
    }
    set_status("Removed attachment");
    return true;
}

void rebuild_attach_queue(void)
{
    if (!g.attach_queue_strip)
        return;
    aroma_node_remove_all_children(g.attach_queue_strip);
    bool in_chat = g.current_page == CHAT_PAGE_ROOMS ||
                   g.current_page == CHAT_PAGE_DIRECT_MESSAGES;
    if (g.pending_attachment_count <= 0 || !in_chat) {
        aroma_node_set_hidden(g.attach_queue_strip, true);
        aroma_ui_request_redraw(NULL);
        return;
    }
    bool reply_vis = g.reply_banner && g.reply_target_id > 0 &&
                     g.reply_target_channel == g.active_channel;
    set_node_y(g.attach_queue_strip,
               reply_vis ? (g.composer_y - 132) : (g.composer_y - 78));
    int strip_w = g.chat_width - 16;
    if (strip_w < 160)
        strip_w = g.chat_width;
    int item_count = g.pending_attachment_count +
                     (g.pending_attachment_count < PENDING_ATTACHMENT_LIMIT ? 1 : 0);
    int content_w = item_count * 66 + 12;
    if (content_w < strip_w)
        content_w = strip_w;
    add_card(g.attach_queue_strip, 0, 0, content_w, 70, COLOR_SURFACE_HIGH,
             14.0f);
    for (int i = 0; i < g.pending_attachment_count; ++i) {
        int x = 6 + i * 66;
        int y = 6;
        const char *p = g.pending_attachment_paths[i];
        AromaNode *thumb = NULL;
        if (p[0] && is_image_ext(p)) {
            thumb = aroma_image_create(g.attach_queue_strip, p, x, y, 58, 58);
            if (thumb) {
                aroma_image_set_corner_radius(thumb, 10.0f);
                aroma_image_set_scale_mode(thumb, AROMA_IMAGE_SCALE_COVER);
            }
        }
        if (!thumb) {
            add_card(g.attach_queue_strip, x, y, 58, 58, COLOR_SURFACE, 10.0f);
            add_label(g.attach_queue_strip, AROMA_ICON_ATTACH_FILE,
                      x + 19, y + 17, LABEL_STYLE_LABEL_LARGE, g.icon_font,
                      COLOR_MUTED);
        }
        AromaNode *rm = add_icon_button(
            g.attach_queue_strip, AROMA_ICON_CLOSE, "Remove",
            x + 38, y - 2, 22, on_remove_pending_attachment,
            (void *)(intptr_t)i, BUTTON_TYPE_FILLED);
        if (rm)
            set_button_colors(rm, 0xCC000000u, 0xFFFFFFFFu);
    }
    if (g.pending_attachment_count < PENDING_ATTACHMENT_LIMIT) {
        int ax = 6 + g.pending_attachment_count * 66;
        AromaNode *add_btn = add_icon_button(
            g.attach_queue_strip, AROMA_ICON_ADD, "Add photo",
            ax, 6, 58, on_gallery_clicked, NULL, BUTTON_TYPE_TONAL);
        if (add_btn)
            set_button_colors(add_btn, COLOR_SURFACE, COLOR_PRIMARY);
    }
    aroma_container_set_content_size(g.attach_queue_strip, dp(content_w),
                                     dp(70));
    aroma_node_set_hidden(g.attach_queue_strip, false);
    aroma_ui_request_redraw(NULL);
}
