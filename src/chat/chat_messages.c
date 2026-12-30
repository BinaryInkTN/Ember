#include "app_state.h"

int wrap_message(const char *text, char lines[][96], int capacity,
                        int available_width)
{
    int count = 0;
    const char *cursor = text;
    while (*cursor && count < capacity) {
        size_t length = strlen(cursor);
        size_t max_chars = (size_t)(available_width / 9);
        if (max_chars < 8)
            max_chars = 8;
        if (max_chars > 84)
            max_chars = 84;
        size_t take = length < max_chars ? length : max_chars;
        if (take < length) {
            size_t split = take;
            while (split > 0 && cursor[split] != ' ')
                --split;
            if (split > 0)
                take = split;
        }
        memcpy(lines[count], cursor, take);
        lines[count][take] = '\0';
        ++count;
        cursor += take;
        while (*cursor == ' ')
            ++cursor;
    }
    if (count == 0) {
        lines[0][0] = '\0';
        return 1;
    }
    return count;
}


 bool on_edit_message_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    MessageActionContext *context = user_data;
    if (!context || context->channel_index < 0 ||
        context->channel_index >= g.channel_count ||
        context->message_index < 0 ||
        context->message_index >=
            g.channels[context->channel_index].message_count)
        return true;
    ChatMessage *message =
        &g.channels[context->channel_index].messages[context->message_index];
    if (g.backend.ready && message->id < 1) {
        set_status("This message is not connected to the backend.");
        return true;
    }
    g.edit_message_id = message->id;
    g.edit_channel_index = context->channel_index;
    g.edit_message_index = context->message_index;
    if (g.edit_input) {
        aroma_textbox_set_text(g.edit_input, message->text);
        aroma_textbox_set_error(g.edit_input, false, NULL);
    }
    if (g.edit_sheet)
        open_sheet(g.edit_sheet);
    return true;
}

 bool on_delete_message_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    MessageActionContext *context = user_data;
    if (!context || context->channel_index < 0 ||
        context->channel_index >= g.channel_count ||
        context->message_index < 0 ||
        context->message_index >=
            g.channels[context->channel_index].message_count)
        return true;
    ChatChannel *channel = &g.channels[context->channel_index];
    ChatMessage *message = &channel->messages[context->message_index];

    bool is_armed = s_armed.channel == context->channel_index &&
                    s_armed.id == message->id &&
                    monotonic_ms() - s_armed.at < DELETE_CONFIRM_MS;
    if (!is_armed) {
        s_armed.channel = context->channel_index;
        s_armed.id = message->id;
        s_armed.at = monotonic_ms();
        rebuild_messages();
        set_status("Tap Confirm delete to remove this message.");
        return true;
    }
    s_armed.channel = -1;

    if (g.backend.ready) {
        if (message->id < 1) {
            set_status("This message is not connected to the backend.");
            return true;
        }
        char path[96];
        snprintf(path, sizeof(path), "/api/messages/%d", message->id);
        cJSON *result = p2p_request(&g.backend, "DELETE", path, NULL);
        if (!result) {
            show_backend_error("Delete failed");
            return true;
        }
        cJSON_Delete(result);
        backend_load_messages(context->channel_index, NULL);
        rebuild_messages();
        set_status("Message deleted");
        return true;
    }
    for (int i = context->message_index; i + 1 < channel->message_count; ++i)
        channel->messages[i] = channel->messages[i + 1];
    if (channel->message_count > 0)
        --channel->message_count;
    rebuild_messages();
    set_status("Message deleted");
    return true;
}

 bool on_pin_message_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    MessageActionContext *context = user_data;
    if (!context || context->channel_index < 0 ||
        context->channel_index >= g.channel_count ||
        context->message_index < 0 ||
        context->message_index >=
            g.channels[context->channel_index].message_count)
        return true;
    ChatMessage *message =
        &g.channels[context->channel_index].messages[context->message_index];
    bool pin = !message->pinned;
    if (g.backend.ready) {
        if (message->id < 1) {
            set_status("This message is not connected to the backend.");
            return true;
        }
        char path[128];
        snprintf(path, sizeof(path), "/api/messages/%d/pin", message->id);
        cJSON *result =
            p2p_request(&g.backend, pin ? "PUT" : "DELETE", path, NULL);
        if (!result) {
            show_backend_error("Pin update failed");
            return true;
        }
        cJSON_Delete(result);
        backend_load_messages(context->channel_index, NULL);
        rebuild_messages();
        set_status(pin ? "Message pinned" : "Message unpinned");
        return true;
    }
    message->pinned = pin;
    rebuild_messages();
    set_status(pin ? "Message pinned" : "Message unpinned");
    return true;
}

static bool parse_iso_date(const char *iso, int *y, int *m, int *d)
{
    if (!iso || strlen(iso) < 10) return false;
    if (sscanf(iso, "%d-%d-%d", y, m, d) != 3) return false;
    return true;
}

static bool same_day_iso(const char *a, const char *b)
{
    int ay=0,am=0,ad=0,by=0,bm=0,bd=0;
    if (!parse_iso_date(a,&ay,&am,&ad) || !parse_iso_date(b,&by,&bm,&bd)) return false;
    return ay==by && am==bm && ad==bd;
}

static void format_date_label(const char *iso, char *out, size_t out_size)
{
    int y=0,m=0,d=0;
    if (!parse_iso_date(iso,&y,&m,&d)) { snprintf(out,out_size,"%s",""); return; }
    time_t now = time(NULL);
    struct tm now_tm;
#ifdef _WIN32
    localtime_s(&now_tm, &now);
#else
    localtime_r(&now, &now_tm);
#endif
    int ny = now_tm.tm_year + 1900;
    int nm = now_tm.tm_mon + 1;
    int nd = now_tm.tm_mday;

    time_t yesterday = now - 86400;
    struct tm y_tm;
#ifdef _WIN32
    localtime_s(&y_tm, &yesterday);
#else
    localtime_r(&yesterday, &y_tm);
#endif
    if (y==ny && m==nm && d==nd) { snprintf(out,out_size,"Today"); return; }
    if (y==y_tm.tm_year+1900 && m==y_tm.tm_mon+1 && d==y_tm.tm_mday) { snprintf(out,out_size,"Yesterday"); return; }
    static const char *months[] = {"Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"};
    const char *mon = (m>=1&&m<=12)?months[m-1]:"";
    if (y == ny) snprintf(out,out_size,"%s %d", mon, d);
    else snprintf(out,out_size,"%s %d, %d", mon, d, y);
}

 bool is_own_message(const ChatMessage *message)
{
    return message && g.current_user_id > 0 && message->sender_id == g.current_user_id;
}


 void clear_reply_target(void)
{
    g.reply_target_id = 0;
    g.reply_target_channel = -1;
    g.reply_target_name[0] = '\0';
    g.reply_target_preview[0] = '\0';
    if (g.reply_banner_text)
        aroma_label_set_text(g.reply_banner_text, "");
    if (g.reply_banner)
        aroma_node_set_hidden(g.reply_banner, true);
    rebuild_attach_queue();
    update_composer_placeholder();
}

 bool on_cancel_reply_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    clear_reply_target();
    set_status("Reply cancelled");
    return true;
}

 bool on_reply_inline_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    MessageActionContext *context = user_data;
    fprintf(stderr, "DBG reply click ctx=%p target=%d/%d id=%d idx=%d\n",
            (void *)context, g.reply_target_id, g.reply_target_channel,
            context ? g.channels[context->channel_index].messages[context->message_index].id : -1,
            context ? context->message_index : -1);
    if (!context || context->channel_index < 0 || context->channel_index >= g.channel_count ||
        context->message_index < 0 || context->message_index >= g.channels[context->channel_index].message_count)
        return true;
    ChatMessage *message = &g.channels[context->channel_index].messages[context->message_index];
    if (g.reply_target_id == message->id && g.reply_target_channel == context->channel_index) {
        clear_reply_target();
        set_status("Reply cancelled");
        return true;
    }
    g.reply_target_id = message->id;
    g.reply_target_channel = context->channel_index;
    snprintf(g.reply_target_name, sizeof(g.reply_target_name), "%s", message->name);
    snprintf(g.reply_target_preview, sizeof(g.reply_target_preview), "%.120s", message->text[0] ? message->text : (message->attachments[0] ? "Attachment" : ""));
    if (g.reply_banner_text) {
        char line[200];
        int available = g.chat_width - 96;
        int max_preview = available / 7;
        if (max_preview < 16)
            max_preview = 16;
        if (max_preview > 52)
            max_preview = 52;
        snprintf(line, sizeof(line), "Replying to %.24s: %.*s",
                 g.reply_target_name, max_preview, g.reply_target_preview);
        aroma_label_set_text(g.reply_banner_text, line);
    }
    if (g.reply_banner)
        aroma_node_set_hidden(g.reply_banner, false);
    rebuild_attach_queue();
    if (g.composer)
        aroma_ui_set_focused_node(g.composer);
    update_composer_placeholder();
    set_status("Replying inline. Tap Reply again to cancel.");
    return true;
}


static struct { int source_id, message_id, dest_id; } s_forward;

static void show_forwarded(int destination_id)
{
    bool loaded = backend_load_channels();
    if (loaded) {
        update_header();
        update_composer_placeholder();
        rebuild_channels();
        rebuild_messages();
        rebuild_members_panel();
    }
    int index = find_channel_by_id(destination_id);
    char status[128];
    snprintf(status, sizeof(status), "Forwarded to %s",
             index >= 0 ? g.channels[index].name : "the conversation");
    set_status(status);
    if (!loaded)
        show_backend_error("Forwarded, but refresh failed");
}

 void poll_forward(void)
{
    if (!s_forward.dest_id)
        return;
    int state = p2p_forward_message(&g.backend, s_forward.source_id,
                                    s_forward.message_id, s_forward.dest_id);
    if (state == 0)
        return;
    int destination_id = s_forward.dest_id;
    s_forward.dest_id = 0;
    if (state < 0)
        show_backend_error("Forward failed");
    else
        show_forwarded(destination_id);
}

static bool forward_selected_message(int destination_id)
{
    int destination = find_channel_by_id(destination_id);
    if (g.forward_message_id < 1 || destination < 0 ||
        destination_id == g.forward_source_id)
        return false;
    if (g.backend.ready) {
        if (s_forward.dest_id) {
            set_status("Still sending your last forward. Try again shortly.");
            return false;
        }
        s_forward.source_id = g.forward_source_id;
        s_forward.message_id = g.forward_message_id;
        s_forward.dest_id = destination_id;
        set_status("Forwarding…");
        poll_forward();
        return true;
    }

    int source_index = find_channel_by_id(g.forward_source_id);
    ChatMessage *message = NULL;
    for (int i = 0; source_index >= 0 &&
                    i < g.channels[source_index].message_count; ++i)
        if (g.channels[source_index].messages[i].id == g.forward_message_id)
            message = &g.channels[source_index].messages[i];
    if (!message) {
        set_status("That message is no longer available.");
        return false;
    }
    ChatChannel *dest = &g.channels[destination];
    if (dest->voice) {
        set_status("Pick a text conversation to forward to.");
        return false;
    }
    char dest_name[48];
    snprintf(dest_name, sizeof(dest_name), "%s", dest->name);

    if (dest->message_count >= MESSAGE_LIMIT) {
        memmove(&dest->messages[0], &dest->messages[1],
                sizeof(dest->messages[0]) * (MESSAGE_LIMIT - 1));
        dest->message_count = MESSAGE_LIMIT - 1;
    }
    int index = dest->message_count++;
    ChatMessage *copy = &dest->messages[index];
    *copy = *message;
    copy->reply_to_id = 0;
    copy->reply_to_name[0] = '\0';
    copy->reply_to_text[0] = '\0';
    copy->edited = false;
    copy->pinned = false;
    copy->missed_call = false;
    copy->sender_id = g.current_user_id;
    snprintf(copy->name, sizeof(copy->name), "You");
    snprintf(copy->time, sizeof(copy->time), "Now");
    copy->created_at[0] = '\0';
    int next_id = 1;
    for (int i = 0; i < index; ++i)
        if (dest->messages[i].id >= next_id)
            next_id = dest->messages[i].id + 1;
    copy->id = next_id;
    rebuild_channels();
    rebuild_messages();
    char status[128];
    snprintf(status, sizeof(status), "Forwarded to %s", dest_name);
    set_status(status);
    return true;
}

static bool on_forward_destination_clicked(AromaNode *node, void *user_data);

static void fill_forward_list(void)
{
    if (!g.forward_list)
        return;
    aroma_node_remove_all_children(g.forward_list);
    int width = g.dialog_form_width;
    int y = 4;
    int count = 0;
    for (int i = 0; i < g.channel_count; ++i) {
        if (g.channels[i].id == g.forward_source_id || g.channels[i].voice)
            continue;
        char label[128];
        snprintf(label, sizeof(label), "%s %s",
                 g.channels[i].direct ? "@" : "#", g.channels[i].name);
        add_button(g.forward_list, label, 0, y, width, 50,
                   on_forward_destination_clicked,
                   (void *)(intptr_t)g.channels[i].id,
                   BUTTON_TYPE_TONAL);
        y += 56;
        ++count;
    }
    if (count == 0)
        add_label(g.forward_list, "No other conversations yet.", 8, 8,
                  LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
    aroma_container_set_content_size(g.forward_list, dp(width), dp(y + 8));
    aroma_container_set_scroll(g.forward_list, 0, 0);
}

 bool on_forward_message_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    MessageActionContext *context = user_data;
    if (!context || context->channel_index < 0 ||
        context->channel_index >= g.channel_count ||
        context->message_index < 0 ||
        context->message_index >=
            g.channels[context->channel_index].message_count)
        return true;
    ChatMessage *message =
        &g.channels[context->channel_index].messages[context->message_index];
    g.forward_source_id = g.channels[context->channel_index].id;
    g.forward_message_id = message->id;
    fill_forward_list();
    if (!g.forward_dialog)
        return true;
    open_sheet(g.forward_dialog);
    set_status("Choose a conversation to forward to.");
    return true;
}

static bool on_forward_destination_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    int destination = (int)(intptr_t)user_data;
    close_sheets();
    forward_selected_message(destination);
    g.forward_source_id = 0;
    g.forward_message_id = 0;
    return true;
}

static bool on_message_sheet_action(AromaNode *node, void *user_data);


static int sheet_message_index(void)
{
    if (s_sheet_msg.channel < 0 || s_sheet_msg.channel >= g.channel_count)
        return -1;
    ChatChannel *channel = &g.channels[s_sheet_msg.channel];
    int i = s_sheet_msg.index;
    if (i >= 0 && i < channel->message_count &&
        channel->messages[i].id == s_sheet_msg.id)
        return i;
    if (s_sheet_msg.id > 0)
        for (i = 0; i < channel->message_count; ++i)
            if (channel->messages[i].id == s_sheet_msg.id)
                return i;
    return -1;
}

enum { MSG_REPLY, MSG_PIN, MSG_FORWARD, MSG_EDIT, MSG_DELETE, MSG_REPORT,
       MSG_BLOCK };

static void fill_message_sheet(void)
{
    int index = sheet_message_index();
    if (!s_message_actions || index < 0)
        return;
    aroma_node_remove_all_children(s_message_actions);
    ChatChannel *channel = &g.channels[s_sheet_msg.channel];
    ChatMessage *message = &channel->messages[index];

    bool can_manage = is_own_message(message) || !g.backend.ready;
    bool armed = s_armed.channel == s_sheet_msg.channel &&
                 s_armed.id == message->id;
    struct { int action; const char *label; } items[6];
    int count = 0;
    items[count].action = MSG_REPLY;
    items[count++].label = "Reply";
    items[count].action = MSG_PIN;
    items[count++].label = message->pinned ? "Unpin" : "Pin";
    items[count].action = MSG_FORWARD;
    items[count++].label = "Forward";
    if (can_manage) {
        items[count].action = MSG_EDIT;
        items[count++].label = "Edit";
        items[count].action = MSG_DELETE;
        items[count++].label = armed ? "Confirm delete" : "Delete";
    } else {
        items[count].action = MSG_REPORT;
        items[count++].label = "Report";
        items[count].action = MSG_BLOCK;
        items[count++].label = "Block user";
    }
    int width = sheet_content_width();
    int half = (width - 8) / 2;
    for (int i = 0; i < count; ++i) {
        AromaNode *button = add_button(
            s_message_actions, items[i].label, (i % 2) * (half + 8),
            (i / 2) * 56, half, 48, on_message_sheet_action,
            (void *)(intptr_t)items[i].action, BUTTON_TYPE_TONAL);
        if (items[i].action == MSG_DELETE && armed && button) {
            set_button_type(button, BUTTON_TYPE_FILLED);
            set_button_colors(button, COLOR_ERROR, COLOR_ON_ERROR);
        }
    }
    aroma_container_set_content_size(s_message_actions, dp(width),
                                     dp(((count + 1) / 2) * 56));
}

static bool on_message_sheet_action(AromaNode *node, void *user_data)
{
    (void)node;
    int action = (int)(intptr_t)user_data;
    int index = sheet_message_index();
    if (index < 0) {
        close_sheets();
        set_status("That message is no longer available.");
        return true;
    }
    ChatChannel *channel = &g.channels[s_sheet_msg.channel];
    ChatMessage *message = &channel->messages[index];
    if (action == MSG_REPORT || action == MSG_BLOCK) {
        int sender = message->sender_id;
        int channel_id = channel->id;
        int message_id = message->id;
        char name[48];
        snprintf(name, sizeof(name), "%s", message->name);
        close_sheets();
        if (action == MSG_BLOCK) {
            (void)friend_block_user(sender, name, "", "");
        } else {
            open_report_sheet(name, sender, channel_id, message_id);
        }
        return true;
    }
    MessageActionContext *context =
        &g.edit_contexts[s_sheet_msg.channel][index];
    context->channel_index = s_sheet_msg.channel;
    context->message_index = index;
    if (action == MSG_DELETE) {
        bool armed = s_armed.channel == s_sheet_msg.channel &&
                     s_armed.id == s_sheet_msg.id &&
                     monotonic_ms() - s_armed.at < DELETE_CONFIRM_MS;
        if (armed)
            close_sheets();
        on_delete_message_clicked(NULL, context);
        if (!armed)
            fill_message_sheet();
        return true;
    }
    close_sheets();
    switch (action) {
    case MSG_REPLY: return on_reply_inline_clicked(NULL, context);
    case MSG_PIN: return on_pin_message_clicked(NULL, context);
    case MSG_FORWARD: return on_forward_message_clicked(NULL, context);
    default: return on_edit_message_clicked(NULL, context);
    }
}

 bool on_more_actions_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    MessageActionContext *context = user_data;
    if (!context || !s_message_sheet)
        return true;
    ChatMessage *message =
        &g.channels[context->channel_index].messages[context->message_index];
    s_sheet_msg.channel = context->channel_index;
    s_sheet_msg.index = context->message_index;
    s_sheet_msg.id = message->id;
    s_armed.channel = -1;
    char summary[128];
    size_t cut = strlen(message->text);
    if (cut > 60) {
        cut = 60;
        while (cut && ((unsigned char)message->text[cut] & 0xC0) == 0x80)
            --cut;
    }
    snprintf(summary, sizeof(summary), "%.*s%s", (int)cut, message->text,
             message->text[cut] ? "..." : "");
    aroma_bottom_sheet_set_title(s_message_sheet, message->name);
    aroma_bottom_sheet_set_message(s_message_sheet, summary);
    fill_message_sheet();
    open_sheet(s_message_sheet);
    return true;
}

 void expire_delete_confirm(void)
{
    if (s_armed.channel < 0 || monotonic_ms() - s_armed.at < DELETE_CONFIRM_MS)
        return;
    s_armed.channel = -1;
    rebuild_messages();
    if (s_message_sheet && aroma_bottom_sheet_is_open(s_message_sheet))
        fill_message_sheet();
    set_status("Delete cancelled");
}



static AromaTimer *s_lp_timer;
static MessageActionContext *s_lp_ctx;
static int s_lp_x;
static int s_lp_y;

static void bubble_lp_cancel(void)
{
    if (s_lp_timer) {
        aroma_timer_cancel(s_lp_timer);
        s_lp_timer = NULL;
    }
    s_lp_ctx = NULL;
}

static bool s_lp_fired; /* a long press must not also count as a tap */
static void bubble_lp_fire(void *user_data)
{
    (void)user_data;
    MessageActionContext *ctx = s_lp_ctx;
    s_lp_timer = NULL;
    s_lp_ctx = NULL;
    if (!ctx || viewer_is_open() || ctx->channel_index != g.active_channel)
        return;
    if (ctx->channel_index < 0 || ctx->channel_index >= g.channel_count)
        return;
    if (ctx->message_index < 0 ||
        ctx->message_index >= g.channels[ctx->channel_index].message_count)
        return;
    s_lp_fired = true;
    on_more_actions_clicked(NULL, ctx);
    aroma_ui_request_redraw(NULL);
}

static bool on_bubble_event(AromaEvent *event, void *user_data)
{
    if (!event || !user_data)
        return false;
    MessageActionContext *ctx = (MessageActionContext *)user_data;
    if (event->event_type == EVENT_TYPE_MOUSE_CLICK ||
        event->event_type == EVENT_TYPE_TOUCH_DOWN) {
        bubble_lp_cancel();
        s_lp_fired = false;
        s_lp_ctx = ctx;
        s_lp_x = event->event_type == EVENT_TYPE_TOUCH_DOWN
                     ? event->data.touch.x
                     : event->data.mouse.x;
        s_lp_y = event->event_type == EVENT_TYPE_TOUCH_DOWN
                     ? event->data.touch.y
                     : event->data.mouse.y;
        s_lp_timer = aroma_timer_create(500, false, bubble_lp_fire, NULL);
        return false;
    }
    if (event->event_type == EVENT_TYPE_MOUSE_MOVE ||
        event->event_type == EVENT_TYPE_TOUCH_MOVE) {
        if (s_lp_timer) {
            int cx = event->event_type == EVENT_TYPE_TOUCH_MOVE
                         ? event->data.touch.x
                         : event->data.mouse.x;
            int cy = event->event_type == EVENT_TYPE_TOUCH_MOVE
                         ? event->data.touch.y
                         : event->data.mouse.y;
            if (abs(cx - s_lp_x) > dp(12) || abs(cy - s_lp_y) > dp(12))
                bubble_lp_cancel();
        }
        return false;
    }
    if (event->event_type == EVENT_TYPE_MOUSE_RELEASE ||
        event->event_type == EVENT_TYPE_TOUCH_UP) {
        bubble_lp_cancel();
        return false;
    }
    return false;
}

static struct { int message, index; } s_photo[64];
static int s_photo_count;

static bool on_photo_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    int n = (int)(intptr_t)user_data;
    bubble_lp_cancel(); /* the release may never reach the long-press handler */
    if (!s_lp_fired)
        viewer_open(s_photo[n].message, s_photo[n].index);
    s_lp_fired = false;
    return true;
}

static void watch_long_press(AromaNode *node, MessageActionContext *ctx)
{
    static const int events[] = {
        EVENT_TYPE_MOUSE_CLICK, EVENT_TYPE_MOUSE_MOVE, EVENT_TYPE_MOUSE_RELEASE,
        EVENT_TYPE_TOUCH_DOWN, EVENT_TYPE_TOUCH_MOVE, EVENT_TYPE_TOUCH_UP};
    for (int i = 0; node && i < 6; ++i)
        aroma_event_subscribe(node->node_id, events[i], on_bubble_event, ctx, 50);
}

/* Photo tiles still waiting for their file. A download does not change the
 * message itself, so these are updated here instead of by a list reload. */
#define WAITING_TILES 64
static struct {
    int channel, message, index, shown;
    AromaNode *label, *bar;
} s_waiting[WAITING_TILES];
static int s_waiting_count;

void poll_message_downloads(void)
{
    bool arrived = false, redraw = false;
    for (int i = 0; i < s_waiting_count; ++i) {
        char path[1024];
        /* also starts the next queued download */
        if (p2p_attachment(s_waiting[i].channel, s_waiting[i].message,
                           s_waiting[i].index, path, sizeof(path)) > 0) {
            arrived = true;
            continue;
        }
        int pct = p2p_download_percent(s_waiting[i].channel,
                                       s_waiting[i].message, s_waiting[i].index);
        if (pct == s_waiting[i].shown)
            continue;
        s_waiting[i].shown = pct;
        char text[24] = "";
        if (pct >= 0)
            snprintf(text, sizeof(text), "%d%%", pct);
        aroma_label_set_text(s_waiting[i].label, text);
        aroma_node_set_hidden(s_waiting[i].bar, pct < 0);
        if (pct >= 0)
            aroma_progressbar_set_progress(s_waiting[i].bar, pct / 100.0f);
        redraw = true;
    }
    if (arrived)
        rebuild_messages(); /* swaps the placeholder for the photo */
    if (arrived || redraw)
        aroma_ui_request_redraw(NULL);
}

 void rebuild_messages(void)
{
    if (!g.messages)
        return;
    int shown_id = g.active_channel >= 0 && g.active_channel < g.channel_count &&
                           !g.channels[g.active_channel].voice
                       ? g.channels[g.active_channel].id
                       : 0;
    bool switched = s_history.channel_id != shown_id;
    if (switched) {
        memset(&s_history, 0, sizeof(s_history));
        s_history.channel_id = shown_id;
        if (shown_id && g.backend.ready)
            (void)backend_load_messages(g.active_channel, NULL);
    }

    bool follow = switched || (!s_history.pinned && history_at_bottom());
    int old_y = 0, old_count = s_history.count, old_top = 0;
    int old_ids[MESSAGE_LIMIT], old_tops[MESSAGE_LIMIT];
    aroma_container_get_scroll(g.messages, NULL, &old_y);
    memcpy(old_ids, s_history.ids, sizeof(old_ids));
    memcpy(old_tops, s_history.tops, sizeof(old_tops));
    while (old_top + 1 < old_count && dp(old_tops[old_top]) < old_y)
        ++old_top;
    bubble_lp_cancel();
    s_history.count = 0;
    s_waiting_count = 0; /* their nodes are removed below */
    s_photo_count = 0;
    s_typing_bubble_label = NULL;
    forget_voice_nodes();
    aroma_node_remove_all_children(g.messages);
    if (g.active_channel < 0 || g.active_channel >= g.channel_count) {
        show_empty_state(AROMA_ICON_FORUM,
                         g.test_mode ? "You're testing offline"
                                     : "No messages yet",
                         g.friend_count > 0
                             ? "Start a chat with your friend."
                             : "Add a friend to start chatting.", true);
        return;
    }
    ChatChannel *channel = &g.channels[g.active_channel];
    if (channel->voice) {
        add_label(g.messages,
                  "This is a voice channel. Open the Voice page to connect.",
                  24, 24, LABEL_STYLE_LABEL_MEDIUM, g.body_font, COLOR_MUTED);
        aroma_container_set_content_size(g.messages, dp(g.chat_width),
                                         dp(g.chat_height));
        return;
    }
    if (channel->message_count == 0 && g.message_search_query[0]) {
        show_empty_state(AROMA_ICON_CHAT, "No matching messages",
                         "Clear the search to see the chat.", false);
        return;
    }
    if (channel->message_count == 0 && channel->direct) {
        char title[80];
        snprintf(title, sizeof(title), "Say Hi to %.40s", channel->name);
        show_empty_state(AROMA_ICON_CHAT, title,
                         "End-to-end encrypted.", false);
        add_centered_button(g.messages, g.chat_width, "Say Hi",
                            (g.chat_height > 184 ? (g.chat_height - 152) / 2
                                                 : 16) + 156,
                            48, on_say_hi, NULL, BUTTON_TYPE_FILLED);
        if (g.chat_height < 240)
            aroma_container_set_content_size(g.messages, dp(g.chat_width),
                                             dp(240));
        return;
    }
    if (channel->message_count == 0) {
        char hint[128];
        snprintf(hint, sizeof(hint), "Say hello to %s%s.",
                 channel->direct ? "" : "#", channel->name);
        bool fits = font_width_dp(g.body_font, hint, 1.0f) <=
                    g.chat_width - 32;
        show_empty_state(AROMA_ICON_CHAT, "No messages yet",
                         fits ? hint : "Say hello to get started.", false);
        return;
    }
    int y = 10;
    s_history.until_id = channel->messages[channel->message_count - 1].id;
    snprintf(s_history.until_at, sizeof(s_history.until_at), "%s",
             channel->messages[channel->message_count - 1].created_at);
    for (int i = 0; i < channel->message_count; ++i) {
        ChatMessage *message = &channel->messages[i];
        if (g.message_search_query[0]) {
            bool match = false;
            if (search_matches(message->text, g.message_search_query)) match = true;
            else if (search_matches(message->name, g.message_search_query)) match = true;
            else if (search_matches(message->attachments, g.message_search_query)) match = true;
            if (!match) continue;
        }

        int row_top = y;
        AromaNode *row = aroma_container_create(g.messages, 0, 0,
                                                g.chat_width, 1000000);
        if (!row)
            break;
        bool own = is_own_message(message);
        bool grouped = false;
        if (i > 0) {
            ChatMessage *prev = &channel->messages[i - 1];
            grouped = prev->sender_id == message->sender_id &&
                      same_day_iso(prev->created_at, message->created_at) &&
                      message->reply_to_id == 0 && prev->reply_to_id == 0;
        }

        if (i == 0 || !same_day_iso(channel->messages[i - 1].created_at, message->created_at)) {
            char date_label[48];
            format_date_label(message->created_at, date_label, sizeof(date_label));
            if (date_label[0]) {
                int pill_w = (int)strlen(date_label) * 7 + 24;
                if (pill_w < 72) pill_w = 72;
                int pill_x = (g.chat_width - pill_w) / 2;
                if (pill_x < 10) pill_x = 10;
                add_card(row, pill_x, y, pill_w, 26, COLOR_SURFACE_HIGH, 13.0f);
                add_label(row, date_label, pill_x + 12, y + 5,
                          LABEL_STYLE_LABEL_SMALL, g.body_font, COLOR_MUTED);
                y += 34;
                grouped = false;
            }
        }

        int bubble_max = g.chat_width - (g.mobile_layout ? 70 : 140);
        if (bubble_max < 180) bubble_max = 180;
        if (bubble_max > 520) bubble_max = 520;
        int content_width = bubble_max - 28;
        if (content_width < 120) content_width = 120;

        char lines[32][96];
        int line_count = 0;
        int max_line_chars = 0;

        const char *body = message->missed_call && own ? "No answer" : message->text;
        char game_preview[160];
        GameKind game_kind = GAME_NONE;
        bool is_game_msg = games_format_invite(
            own ? "You" : message->name, body, game_preview,
            (int)sizeof(game_preview), &game_kind);
        if (is_game_msg)
            body = game_preview;
        if (body[0] && !message->voice_ms) {
            line_count = wrap_message(body, lines, 32, content_width);
            for (int l = 0; l < line_count; ++l) {
                int len = (int)strlen(lines[l]);
                if (len > max_line_chars) max_line_chars = len;
            }
        }
        bool has_files = false;
        for (int a = 0; a < message->attachment_count; ++a)
            if (a >= PENDING_ATTACHMENT_LIMIT || !((message->image_mask >> a) & 1))
                has_files = true;
        if (max_line_chars == 0 && has_files) max_line_chars = (int)strlen(message->attachments) + 6;
        if (message->text[0] && has_files) {

            int len = (int)strlen(message->attachments) + 6;
            if (len > max_line_chars) max_line_chars = len;
        }
        if (max_line_chars < 10) max_line_chars = 10;
        int bubble_w = max_line_chars * 7 + 28;
        if (bubble_w < 132) bubble_w = 132;
        if (bubble_w > bubble_max) bubble_w = bubble_max;


        if (message->attachment_count > 0 && bubble_w < 170)
            bubble_w = 170;

        if (message->voice_ms && bubble_w < 260)
            bubble_w = bubble_max < 260 ? bubble_max : 260;

        if (message->missed_call && bubble_w < 170)
            bubble_w = 170;

        int text_h = (line_count > 0 ? line_count * 22 : 0);
        int quote_h = 0;
        if (message->reply_to_id > 0 && (message->reply_to_name[0] || message->reply_to_text[0]))
            quote_h = 40;
        int attachment_h = 0;
        if (has_files && message->attachments[0]) {
            char attachment_text[240];
            snprintf(attachment_text, sizeof(attachment_text), "File: %s", message->attachments);
            char alines[3][96];
            attachment_h = wrap_message(attachment_text, alines, 3, content_width) * 20 + 4;
        }
        int voice_h = message->voice_ms ? 48 : 0;
        int photos = 0;
        int photo_idxs[PENDING_ATTACHMENT_LIMIT];
        for (int i = 0; i < message->attachment_count && i < PENDING_ATTACHMENT_LIMIT; ++i)
            if ((message->image_mask >> i) & 1)
                photo_idxs[photos++] = i;
        int grid_w = bubble_max < 270 ? bubble_max : 270;
        int cols = photos >= 5 || photos == 3 ? 3 : photos >= 2 ? 2 : 1;
        int tile_w = (grid_w - (cols - 1) * 3) / cols;
        int tile_h = photos == 1 ? grid_w * 3 / 4 : tile_w;
        int grid_h = photos ? ((photos + cols - 1) / cols) * (tile_h + 3) - 3 : 0;
        int files_h = (message->attachment_count - photos) * 48;
        bool show_join_btn = is_game_msg && game_kind != GAME_NONE &&
                             games_can_join_message(g.active_channel, i);
        int body_h = quote_h + text_h + attachment_h + voice_h + files_h +
                     (message->missed_call ? 48 : 0) + (show_join_btn ? 48 : 0);
        bool has_card = !photos || body_h > 0;
        int card_h = 16 + body_h + (photos ? 0 : 22);
        if (card_h < 44) card_h = 44;
        int bubble_h = card_h;
        if (photos) {
            bubble_h = (has_card ? card_h + 4 : 0) + grid_h + 20;
            if (!has_card) bubble_w = grid_w;
        }

        int left_x = 10;
        int avatar_space = (!grouped && !own) ? 34 : 0;
        int bubble_x = own ? (g.chat_width - bubble_w - 12) : (left_x + avatar_space);
        if (bubble_x < left_x) bubble_x = left_x;

        if (!grouped && !own) {
            add_avatar(row, message->name, left_x, y + 2, 30,
                       message->sender_id);
            add_label(row, message->name, bubble_x + 2, y - 2, LABEL_STYLE_LABEL_SMALL,
                      g.body_font, COLOR_MUTED);
        }

        int name_offset = (!grouped && !own) ? 18 : 0;
        uint32_t bubble_color = own ? COLOR_PRIMARY_CONTAINER : COLOR_SURFACE_HIGH;
        uint32_t bubble_text = own ? COLOR_ON_PRIMARY_CONTAINER : COLOR_TEXT;
        if (has_card && !own && p2p_text_mentions(message->text))
            add_bubble(row, bubble_x - 2, y + name_offset - 2,
                     bubble_w + 4, card_h + 4, COLOR_PRIMARY, 22.0f);
        MessageActionContext *message_context =
            &g.edit_contexts[g.active_channel][i];
        message_context->channel_index = g.active_channel;
        message_context->message_index = i;
        AromaNode *bubble_node = has_card
            ? add_card(row, bubble_x, y + name_offset, bubble_w, card_h,
                       bubble_color, 20.0f)
            : NULL;
        if (bubble_node) {
            float rad = 20.0f;
            float lim = (bubble_w < card_h ? bubble_w : card_h) / 2.0f;
            if (rad > lim) rad = lim;
#ifdef __ANDROID__
            rad = aroma_android_dp_to_px_f(rad);
#endif
            aroma_card_set_corner_radius(bubble_node, rad);
            aroma_event_subscribe(bubble_node->node_id, EVENT_TYPE_MOUSE_CLICK,
                                  on_bubble_event, message_context, 50);
            aroma_event_subscribe(bubble_node->node_id, EVENT_TYPE_MOUSE_MOVE,
                                  on_bubble_event, message_context, 50);
            aroma_event_subscribe(bubble_node->node_id, EVENT_TYPE_MOUSE_RELEASE,
                                  on_bubble_event, message_context, 50);
            aroma_event_subscribe(bubble_node->node_id, EVENT_TYPE_TOUCH_DOWN,
                                  on_bubble_event, message_context, 50);
            aroma_event_subscribe(bubble_node->node_id, EVENT_TYPE_TOUCH_MOVE,
                                  on_bubble_event, message_context, 50);
            aroma_event_subscribe(bubble_node->node_id, EVENT_TYPE_TOUCH_UP,
                                  on_bubble_event, message_context, 50);
        }

        int inner_y = y + name_offset + 10;
        if (message->reply_to_id > 0 && (message->reply_to_name[0] || message->reply_to_text[0])) {
            add_card(row, bubble_x + 10, inner_y, 3, 30, own ? COLOR_ON_PRIMARY_CONTAINER : COLOR_PRIMARY, 2.0f);
            char qname[64];
            snprintf(qname, sizeof(qname), "%.24s", message->reply_to_name[0] ? message->reply_to_name : "Message");
            add_label(row, qname, bubble_x + 18, inner_y, LABEL_STYLE_LABEL_SMALL,
                      g.small_font, own ? COLOR_ON_PRIMARY_CONTAINER : COLOR_PRIMARY);
            char qtext[96];
            snprintf(qtext, sizeof(qtext), "%.42s%s", message->reply_to_text,
                     strlen(message->reply_to_text) > 42 ? "…" : "");
            add_label(row, qtext[0] ? qtext : "Original message", bubble_x + 18, inner_y + 16,
                      LABEL_STYLE_LABEL_SMALL, g.small_font, own ? COLOR_ON_PRIMARY_CONTAINER : COLOR_MUTED);
            inner_y += 40;
        }

        if (line_count) {
            for (int line = 0; line < line_count; ++line)
                add_label(row, lines[line], bubble_x + 12,
                          inner_y + line * 22, LABEL_STYLE_LABEL_MEDIUM,
                          g.body_font, bubble_text);
            inner_y += line_count * 22;
        }

        if (has_files && message->attachments[0]) {
            char attachment_text[240];
            snprintf(attachment_text, sizeof(attachment_text), "File: %s", message->attachments);
            char alines[3][96];
            int a_count = wrap_message(attachment_text, alines, 3, content_width);
            for (int line = 0; line < a_count; ++line)
                add_label(row, alines[line], bubble_x + 12,
                          inner_y + line * 20, LABEL_STYLE_LABEL_SMALL,
                          g.body_font, own ? COLOR_ON_PRIMARY_CONTAINER : COLOR_PRIMARY);
            inner_y += a_count * 20;
        }

        for (int i = 0; i < message->attachment_count && i < 10; ++i) {
            if (message->image_mask & (1u << i)) continue;
            intptr_t key = (intptr_t)message->id * 32 + i * 2;
            add_button(row, "Open", bubble_x + 10, inner_y, 72, 44,
                       on_file_clicked, (void *)key, BUTTON_TYPE_TONAL);
            add_button(row, "Save", bubble_x + 88, inner_y, 72, 44,
                       on_file_clicked, (void *)(key + 1), BUTTON_TYPE_TONAL);
            inner_y += 48;
        }
        if (message->voice_ms) {
            add_voice_player(row, bubble_x + 10, inner_y, bubble_w - 20,
                             message->id, message->voice_ms, bubble_text);
            inner_y += 48;
        }

        if (message->missed_call && channel->direct) {
            add_button(row, own ? "Call again" : "Call back", bubble_x + 10,
                       inner_y, 150, 44, on_call_back, NULL, BUTTON_TYPE_TONAL);
            inner_y += 48;
        }
        if (show_join_btn) {
            add_button(row, "Join game", bubble_x + 10,
                       inner_y, 140, 44,
                       (bool (*)(AromaNode *, void *))on_join_game_message,
                       (void *)(intptr_t)game_kind, BUTTON_TYPE_FILLED);
            inner_y += 48;
        }

        int meta_left = bubble_x, meta_right = bubble_x + bubble_w;
        if (photos) {
            int gx = own ? g.chat_width - grid_w - 12 : left_x + avatar_space;
            int gy = y + name_offset + (has_card ? card_h + 4 : 0);
            float radius = photos == 1 ? 16.0f : 8.0f;
            for (int p = 0; p < photos; ++p) {
                /* a short last row hugs the sender's side */
                int in_row = photos - p / cols * cols;
                int shift = own && in_row < cols ? (cols - in_row) * (tile_w + 3) : 0;
                int tx = gx + shift + (p % cols) * (tile_w + 3);
                int ty = gy + (p / cols) * (tile_h + 3);
                int slot = -1;
                if (s_photo_count < 64) {
                    slot = s_photo_count++;
                    s_photo[slot].message = message->id;
                    s_photo[slot].index = photo_idxs[p];
                }
                char img_path[1024];
                img_path[0] = '\0';
                int st = p2p_attachment(channel->id, message->id, photo_idxs[p],
                                        img_path, sizeof(img_path));
                AromaNode *thumb = NULL;
                if (st > 0 && img_path[0])
                    thumb = aroma_image_create(row, img_path, tx, ty,
                                               tile_w, tile_h);
                if (thumb) {
                    aroma_image_set_corner_radius(thumb, radius);
                    aroma_image_set_scale_mode(thumb, AROMA_IMAGE_SCALE_COVER);
                    /* An image gets no input events by itself: a clear button
                     * on top takes the tap and the long press. */
                    if (slot >= 0)
                        watch_long_press(
                            add_button(row, "", tx, ty, tile_w, tile_h,
                                       on_photo_clicked,
                                       (void *)(intptr_t)slot, BUTTON_TYPE_TEXT),
                            message_context);
                    continue;
                }
                add_card(row, tx, ty, tile_w, tile_h, COLOR_SURFACE, radius);
                add_label(row, AROMA_ICON_PHOTO, tx + tile_w / 2 - 10,
                          ty + tile_h / 2 - 16, LABEL_STYLE_LABEL_LARGE,
                          g.icon_font, COLOR_MUTED);
                AromaNode *ptext = add_label(row, "", tx + tile_w / 2 - 12,
                                             ty + tile_h / 2 + 8,
                                             LABEL_STYLE_LABEL_SMALL,
                                             g.small_font, COLOR_PRIMARY);
                AromaNode *bar = aroma_progressbar_create(
                    row, tx + 8, ty + tile_h - 14, tile_w - 16, 4,
                    PROGRESS_TYPE_DETERMINATE);
                if (bar)
                    aroma_node_set_hidden(bar, true);
                if (ptext && bar && s_waiting_count < WAITING_TILES) {
                    s_waiting[s_waiting_count].channel = channel->id;
                    s_waiting[s_waiting_count].message = message->id;
                    s_waiting[s_waiting_count].index = photo_idxs[p];
                    s_waiting[s_waiting_count].shown = -1;
                    s_waiting[s_waiting_count].label = ptext;
                    s_waiting[s_waiting_count].bar = bar;
                    ++s_waiting_count;
                }
                if (slot >= 0)
                    watch_long_press(
                        add_button(row, "", tx, ty, tile_w, tile_h,
                                   on_photo_clicked, (void *)(intptr_t)slot,
                                   BUTTON_TYPE_TEXT),
                        message_context);
            }
            meta_left = gx;
            meta_right = gx + grid_w;
        }

        char meta[96];
        snprintf(meta, sizeof(meta), "%s", message->time[0] ? message->time : "");
        if (message->edited && strlen(meta) + 9 < sizeof(meta)) strcat(meta, " edited");
        if (message->pinned && strlen(meta) + 8 < sizeof(meta)) strcat(meta, " pin");

        bool read = own && channel->direct && message->id > 0 &&
                    channel->peer_last_read_message_id >= message->id;
        int tick_w = own ? (read ? 24 : 18) : 0;
        int meta_chars = 0;
        for (const char *c = meta; *c; ++c)
            meta_chars += ((unsigned char)*c & 0xC0) != 0x80;
        int meta_w = meta_chars * 7 + (own ? tick_w + 4 : 0);
        int meta_x = meta_right - meta_w - 12;
        if (meta_x < meta_left + 10) meta_x = meta_left + 10;
        uint32_t meta_color = own && !photos ? COLOR_ON_PRIMARY_CONTAINER : COLOR_MUTED;
        add_label(row, meta, meta_x, y + name_offset + bubble_h - 20,
                  LABEL_STYLE_LABEL_SMALL, g.small_font, meta_color);
        if (own) {
            int tick_x = meta_x + meta_w - tick_w;
            int tick_y = y + name_offset + bubble_h - 22;
            add_label(row, AROMA_ICON_CHECK, tick_x, tick_y,
                      LABEL_STYLE_LABEL_SMALL, g.icon_font, meta_color);
            if (read)
                add_label(row, AROMA_ICON_CHECK, tick_x + 6, tick_y,
                          LABEL_STYLE_LABEL_SMALL, g.icon_font, meta_color);
        }

        int action_x = bubble_x;
        int action_y = y + name_offset + bubble_h + 4;
        s_history.ids[s_history.count] = message->id;
        s_history.tops[s_history.count++] = y + name_offset;
        AromaNode *action_button = NULL;

#define ACTION(label, w, cb, ctx) \
        (action_x + (w) > g.chat_width - 8 ? (action_x = 10, action_y += 48) : 0, \
         action_button = add_button(row, label, action_x, action_y, (w), \
                                    44, cb, ctx, BUTTON_TYPE_TEXT), \
         action_x += (w) + 8)
        ACTION("Reply", 44, on_reply_inline_clicked, message_context);
        set_button_icon(action_button, AROMA_ICON_REPLY, "Reply");
        ACTION("More", 44, on_more_actions_clicked, message_context);
        set_button_icon(action_button, AROMA_ICON_MORE_HORIZ, "More actions");
#undef ACTION

        y = action_y + 52;
        AromaRect *row_rect = aroma_node_get_rect(row);
        if (row_rect) {
            int row_top_px = dp(row_top);
            row_rect->x = 0;
            row_rect->y = row_top_px;
            row_rect->width = dp(g.chat_width);
            row_rect->height = dp(y - row_top);
            for (uint64_t child_index = 0;
                 child_index < row->child_count; ++child_index) {
                AromaNode *child = row->child_nodes[child_index];
                AromaRect *child_rect =
                    child ? aroma_node_get_rect(child) : NULL;
                if (child_rect)
                    child_rect->y -= row_top_px;
            }
        }
    }
    if (g.typing_banner[0] ||
        (g.active_channel >= 0 && g.active_channel < CHANNEL_LIMIT &&
         g_typing_in_channel[g.active_channel])) {
        const char *t_text = "typing...";
        int tw = font_width_dp(g.small_font, t_text, 1.0f);
        int lh = font_line_height_dp(g.small_font);
        int bh = 32;
        int bw = tw + 28;
        if (bw < 84)
            bw = 84;
        add_bubble(g.messages, 14, y + 2, bw, bh, COLOR_SURFACE_HIGH, 16.0f);
        s_typing_bubble_label = add_label(g.messages, "typing.", 28,
                                          y + 2 + (bh - lh) / 2,
                                          LABEL_STYLE_LABEL_SMALL,
                                          g.small_font, COLOR_MUTED);
        y += 42;
    }
    {
        const char *e2ee_text = "End-to-end encrypted";
        int icon_w = font_width_dp(g.icon_font, AROMA_ICON_LOCK, 1.0f);
        int text_w = font_width_dp(g.small_font, e2ee_text, 1.0f);
        int icon_lh = font_line_height_dp(g.icon_font);
        int text_lh = font_line_height_dp(g.small_font);
        int gap = 6;
        int content_w = icon_w + gap + text_w;
        int pill_h = 30;
        int pill_w = content_w + 28;
        if (pill_w > g.chat_width - 24)
            pill_w = g.chat_width - 24;
        int pill_x = (g.chat_width - pill_w) / 2;
        if (pill_x < 12)
            pill_x = 12;
        int content_x = pill_x + (pill_w - content_w) / 2;
        add_bubble(g.messages, pill_x, y + 4, pill_w, pill_h,
                   COLOR_SURFACE_HIGH, 15.0f);
        add_label(g.messages, AROMA_ICON_LOCK, content_x,
                  y + 4 + (pill_h - icon_lh) / 2,
                  LABEL_STYLE_LABEL_SMALL, g.icon_font, COLOR_PRIMARY);
        add_label(g.messages, e2ee_text, content_x + icon_w + gap,
                  y + 4 + (pill_h - text_lh) / 2,
                  LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
        y += 40;
    }
    int height = y + 24;
    games_sync_from_channel(g.active_channel);
    aroma_container_set_content_size(g.messages, dp(g.chat_width), dp(height));
    int scroll = dp(height > g.chat_height ? height - g.chat_height : 0);
    if (!follow) {

        bool found = false;
        for (int n = 0; n < old_count && !found; ++n) {
            int o = (old_top + n) % old_count;
            for (int i = 0; i < s_history.count && !found; ++i)
                if (s_history.ids[i] == old_ids[o]) {
                    scroll = clamp_int(dp(s_history.tops[i]) -
                                           (dp(old_tops[o]) - old_y),
                                       0, scroll);
                    found = true;
                }
        }
    }
    aroma_container_set_scroll(g.messages, 0, scroll);
}


static bool apply_message_edit(void)
{
    if (!g.edit_input || g.edit_message_id < 1) {
        if (g.edit_sheet)
            aroma_bottom_sheet_hide(g.edit_sheet);
        return true;
    }
    const char *raw = aroma_textbox_get_text(g.edit_input);
    if (text_is_blank(raw)) {
        aroma_textbox_set_error(g.edit_input, true,
                                "Message cannot be empty.");
        return false;
    }
    if (g.backend.ready) {
        cJSON *body = cJSON_CreateObject();
        if (!body) {
            aroma_textbox_set_error(g.edit_input, true,
                                    "Could not prepare the edit request.");
            return false;
        }
        cJSON_AddStringToObject(body, "content", raw);
        char path[96];
        snprintf(path, sizeof(path), "/api/messages/%d",
                 g.edit_message_id);
        cJSON *result =
            p2p_request(&g.backend, "PATCH", path, body);
        cJSON_Delete(body);
        if (!result) {
            aroma_textbox_set_error(g.edit_input, true,
                                    p2p_error(&g.backend));
            return false;
        }
        cJSON_Delete(result);
        if (g.edit_channel_index >= 0 &&
            g.edit_channel_index < g.channel_count)
            (void)backend_load_messages(g.edit_channel_index, NULL);
        rebuild_messages();
    } else if (g.edit_channel_index >= 0 &&
               g.edit_channel_index < g.channel_count &&
               g.edit_message_index >= 0 &&
               g.edit_message_index <
                   g.channels[g.edit_channel_index].message_count) {
        ChatMessage *message =
            &g.channels[g.edit_channel_index].messages[g.edit_message_index];
        snprintf(message->text, sizeof(message->text), "%s", raw);
        message->edited = true;
        rebuild_messages();
    }
    aroma_textbox_set_error(g.edit_input, false, NULL);
    if (g.edit_sheet)
        aroma_bottom_sheet_hide(g.edit_sheet);
    set_status("Message updated");
    return true;
}

 void on_close_edit(void *user_data)
{
    (void)user_data;
    if (g.edit_sheet)
        aroma_bottom_sheet_hide(g.edit_sheet);
}

static void on_save_edit_action(void *user_data)
{
    (void)user_data;
    (void)apply_message_edit();
}

 bool on_save_edit_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    on_save_edit_action(user_data);
    return true;
}

 bool on_edit_submit(AromaNode *node, const char *text,
                           void *user_data)
{
    (void)node;
    (void)text;
    (void)user_data;
    return apply_message_edit();
}


 void hide_mention_nodes(bool banner_too)
{
    for (int i = 0; i < 3; ++i)
        if (s_mention_buttons[i])
            aroma_node_set_hidden(s_mention_buttons[i], true);
    if (banner_too && s_mention_banner)
        aroma_node_set_hidden(s_mention_banner, true);
}


static const char *mention_start(const char *text)
{
    const char *at = text ? strrchr(text, '@') : NULL;
    if (!at || (at > text && at[-1] != ' ') || strchr(at, ' '))
        return NULL;
    return at;
}

static int add_mention_candidate(int count, const char *name,
                                 const char *username, const char *typed)
{
    size_t len = strlen(typed);
    if (count < 3 && name[0] &&
        (strncasecmp(name, typed, len) == 0 ||
         strncasecmp(username, typed, len) == 0))
        snprintf(s_mention_names[count++], sizeof(s_mention_names[0]), "%s",
                 name);
    return count;
}

 void update_mention_suggestions(const char *text)
{
    hide_mention_nodes(false);
    const char *at = mention_start(text);
    if (!at || !g.backend.ready || g.active_channel < 0 ||
        g.active_channel >= g.channel_count)
        return;
    ChatChannel *channel = &g.channels[g.active_channel];
    int count = 0;
    if (channel->direct) {
        count = add_mention_candidate(count, channel->name, "", at + 1);
    } else {
        char path[64];
        snprintf(path, sizeof(path), "/api/guilds/%d/members",
                 channel->guild_id);
        cJSON *root = p2p_request(&g.backend, "GET", path, NULL);
        const cJSON *entry = NULL;
        cJSON_ArrayForEach(entry,
                           cJSON_GetObjectItemCaseSensitive(root, "members")) {
            const cJSON *user =
                cJSON_GetObjectItemCaseSensitive(entry, "user");
            char name[48] = "", username[48] = "";
            if (json_number(user, "id") == g.current_user_id ||
                !copy_json_text(name, sizeof(name), user, "displayName"))
                continue;
            (void)copy_json_text(username, sizeof(username), user,
                                 "username");
            count = add_mention_candidate(count, name, username, at + 1);
        }
        cJSON_Delete(root);
        count = add_mention_candidate(count, "everyone", "", at + 1);
    }
    for (int i = 0; i < count; ++i) {
        if (!s_mention_buttons[i])
            continue;
        char label[24];
        snprintf(label, sizeof(label), "@%.12s", s_mention_names[i]);
        aroma_button_set_label(s_mention_buttons[i], label);
        aroma_node_set_hidden(s_mention_buttons[i], false);
    }
}

 bool on_mention_pick(AromaNode *node, void *user_data)
{
    (void)node;
    int i = (int)(intptr_t)user_data;
    const char *text = g.composer ? aroma_textbox_get_text(g.composer) : NULL;
    const char *at = mention_start(text);
    if (at) {
        char out[256];
        snprintf(out, sizeof(out), "%.*s@%s ", (int)(at - text), text,
                 s_mention_names[i]);
        aroma_textbox_set_text(g.composer, out);
        aroma_ui_set_focused_node(g.composer);
        if (g.send_button)
            aroma_button_set_disabled(g.send_button, false);
    }
    hide_mention_nodes(false);
    aroma_ui_request_redraw(NULL);
    return true;
}

 bool on_mention_open(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    hide_mention_nodes(true);
    int index = find_channel_by_id(s_mention_channel);
    if (index >= 0)
        open_activity_channel(index);
    return true;
}
