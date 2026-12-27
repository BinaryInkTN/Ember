#include "app_state.h"

 void update_typing_ui(void) {
    if (g_typing_label)
        aroma_node_set_hidden(g_typing_label, true);
    if (g.typing_label)
        aroma_label_set_text(g.typing_label, "");
}


bool webrtc_poll_event(AromaRtcEvent *out);
void webrtc_init(const char *base_url, const char *token, int self_id);
void webrtc_deinit(void);


 bool search_matches(const char *text, const char *query)
{
    if (!query || !*query || !text)
        return true;
    size_t query_length = strlen(query);
    size_t text_length = strlen(text);
    for (size_t i = 0; i + query_length <= text_length; ++i) {
        size_t j = 0;
        while (j < query_length &&
               tolower((unsigned char)text[i + j]) ==
                   tolower((unsigned char)query[j]))
            ++j;
        if (j == query_length)
            return true;
    }
    return false;
}

 bool channel_matches(const ChatChannel *channel, const char *query)
{
    if (!channel || !query || !*query ||
        search_matches(channel->name, query) ||
        search_matches(channel->topic, query))
        return true;
    for (int i = 0; i < channel->message_count; ++i) {
        if (search_matches(channel->messages[i].text, query))
            return true;
    }
    return false;
}

bool on_channel_selected(AromaNode *node, void *user_data)
{
    (void)node;
    ChannelContext *context = user_data;
    if (!context || context->channel_index < 0 ||
        context->channel_index >= g.channel_count)
        return true;
    bool changes_view = g.active_channel != context->channel_index ||
                        (g.mobile_layout && g.current_page == CHAT_PAGE_CHATS);
    g.active_channel = context->channel_index;
    ChatChannel *channel = &g.channels[g.active_channel];
    g.pending_attachment_count = 0;
    rebuild_attach_queue();
    clear_reply_target();
    if (voice_note_recording()) {
        voice_note_cancel();
        set_button_icon(g.mic_button, AROMA_ICON_MIC, "Record voice message");
    }
    g.typing_banner[0] = '\0';
    if (g.typing_label)
        aroma_label_set_text(g.typing_label, "");
    if (channel->voice) {
        update_header();
        update_composer_placeholder();
        rebuild_channels();
        rebuild_members_panel();
        return on_call_clicked(NULL, NULL);
    }
    g.direct_mode = channel->direct;
    if (g.mobile_layout && g.channels_sheet &&
        aroma_bottom_sheet_is_open(g.channels_sheet))
        aroma_bottom_sheet_hide(g.channels_sheet);
    if (g.backend.ready)
        (void)backend_mark_read(g.active_channel);
    update_header();
    update_composer_placeholder();
    rebuild_channels();
    rebuild_messages();
    rebuild_members_panel();
    set_status(channel->direct ? "Direct messages" : "Channels");
    if (g.mobile_layout)
        show_page(channel->direct ? CHAT_PAGE_DIRECT_MESSAGES
                                  : CHAT_PAGE_ROOMS);
    if (changes_view)
        animate_chat(true);
    return true;
}

bool on_search_changed(AromaNode *node, const char *text, void *user_data)
{
    (void)node;
    (void)user_data;
    rebuild_channels();
    if (!text || !text[0]) {
        if (g.message_search_query[0]) {
            g.message_search_query[0] = '\0';
            s_history.channel_id = 0;
            rebuild_messages();
            set_status("Message filter cleared");
        }
    }
    return true;
}

bool on_search_submit(AromaNode *node, const char *text, void *user_data)
{
    (void)node;
    (void)user_data;
    if (!text || strspn(text, " \t\r\n") == strlen(text)) {
        g.message_search_query[0] = '\0';
        s_history.channel_id = 0;
        rebuild_messages();
        set_status("Message filter cleared");
        return true;
    }
    snprintf(g.message_search_query, sizeof(g.message_search_query), "%s", text);
    s_history.channel_id = 0;
    rebuild_messages();
    char msg[128];
    snprintf(msg, sizeof(msg), "Filtering messages for \"%s\"", g.message_search_query);
    set_status(msg);
    return true;
}

bool on_category_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    int i = (int)(intptr_t)user_data;
    s_collapsed[i] = !s_collapsed[i];
    rebuild_channels();
    aroma_ui_request_redraw(NULL);
    return true;
}

static void copy_short_name(char *out, size_t size, const char *name,
                            int max_chars)
{
    size_t n = 0;
    for (int chars = 0; name[n]; ++n)
        if (((unsigned char)name[n] & 0xC0) != 0x80 && chars++ == max_chars)
            break;
    if (n >= size)
        for (n = size - 1; n && ((unsigned char)name[n] & 0xC0) == 0x80;)
            --n;
    memcpy(out, name, n);
    out[n] = '\0';
}


static bool on_online_bar_wheel(AromaEvent *event, void *user_data)
{
    AromaNode *bar = user_data;
    float delta = event->data.mouse.scroll_x != 0.0f
                      ? event->data.mouse.scroll_x
                      : event->data.mouse.scroll_y;
    AromaRect *view = aroma_node_get_rect(bar);
    if (delta == 0.0f || !view)
        return false;
    int step = (int)(delta * 50.0f);
    step = step > 68 ? 68 : (step < -68 ? -68 : step);
    int content = 0;
    aroma_container_get_content_size(bar, &content, NULL);
    if (content > view->width)
        aroma_container_scroll_by(bar, -step, 0);
    else
        aroma_container_scroll_by(g.channel_list, 0, -step);
    return true;
}

static const ChatGuild *owned_guild(int id)
{
    for (int i = 0; g.backend.ready && i < g.guild_count; ++i)
        if (g.guilds[i].id == id && g.guilds[i].owner)
            return &g.guilds[i];
    return NULL;
}

 void rebuild_channels(void)
{
    if (!g.channel_list)
        return;

    int online_scroll = 0;
    for (uint64_t i = 0; i < g.channel_list->child_count; ++i)
        if (g.channel_list->child_nodes[i] == s_online_bar && s_online_bar)
            aroma_container_get_scroll(s_online_bar, &online_scroll, NULL);
    s_online_bar = NULL;
    aroma_node_remove_all_children(g.channel_list);
    s_list_top_offset = 0;
    const char *query = g.search ? aroma_search_bar_get_text(g.search) : "";
    if (!query)
        query = "";
    int list_w = g.channel_list_width > 0 ? g.channel_list_width : 180;

    bool show_people = g.backend.ready && !query[0] &&
                       (g.mobile_layout ? s_chat_filter != 2 : g.direct_mode);
    int online_count = 0;
    if (show_people) {
        for (int i = 0; i < g.friend_count; ++i) {
            const char *presence = g.friends[i].presence;
            if (presence[0] && strcmp(presence, "offline") != 0 &&
                strcmp(presence, "invisible") != 0)
                ++online_count;
        }
    }
    if (show_people && online_count > 0 && list_w >= 140) {
        char heading[64];
        snprintf(heading, sizeof(heading), "Online now · %d", online_count);
        add_label(g.channel_list, heading, 12, 4, LABEL_STYLE_LABEL_SMALL,
                  g.small_font, COLOR_MUTED);
        int bar_y = 26;
        int bar_h = 78;
        AromaNode *bar = aroma_container_create(g.channel_list, 0, bar_y,
                                                list_w, bar_h);
        if (bar) {
            make_scrollable(bar);
            aroma_container_set_scroll_direction(bar,
                                                 AROMA_SCROLL_HORIZONTAL);
            aroma_container_set_clip_children(bar, true);
            aroma_container_show_scrollbar(bar, true);
            aroma_event_subscribe(bar->node_id, EVENT_TYPE_MOUSE_SCROLL,
                                  on_online_bar_wheel, bar, 10);
            int item_x = 8;
            for (int i = 0; i < g.friend_count; ++i) {
                FriendEntry *entry = &g.friends[i];
                const char *presence = entry->presence;
                if (!presence[0] || strcmp(presence, "offline") == 0 ||
                    strcmp(presence, "invisible") == 0)
                    continue;
                add_avatar(bar, entry->name, item_x + 12, 8, 40,
                           entry->user_id);
                uint32_t dot_color = COLOR_GREEN;
                if (strcmp(presence, "idle") == 0)
                    dot_color = COLOR_WARN;
                else if (strcmp(presence, "dnd") == 0)
                    dot_color = COLOR_ERROR;
                add_card(bar, item_x + 40, 34, 12, 12, dot_color, 6.0f);
                char label[32];
                g.friend_message_contexts[i].request_id = 0;
                g.friend_message_contexts[i].user_id = entry->user_id;
                add_button(bar, "", item_x, 0, 66, 50,
                           on_friend_message,
                           &g.friend_message_contexts[i],
                           BUTTON_TYPE_TEXT);

                copy_short_name(label, sizeof(label), entry->name, 8);
                for (int chars = 7;
                     chars > 1 &&
                     font_width_dp(g.small_font, label, 0.8f) > 50;
                     --chars)
                    copy_short_name(label, sizeof(label), entry->name, chars);
                AromaNode *name = add_button(
                    bar, label, item_x - 1, 50, 66, 24, on_friend_message,
                    &g.friend_message_contexts[i], BUTTON_TYPE_TEXT);
                if (name) {
                    set_button_font_keep_size(name, g.small_font);
                    aroma_button_set_text_scale(name, 0.8f);
                    set_button_colors(name,
                                      aroma_theme_get_global().colors.surface,
                                      COLOR_TEXT);
                }
                item_x += 68;
            }
            aroma_container_set_content_size(bar, dp(item_x + 8),
                                             dp(bar_h));
            int max_scroll = dp(item_x + 8) - dp(list_w);
            if (online_scroll > max_scroll)
                online_scroll = max_scroll > 0 ? max_scroll : 0;
            aroma_container_set_scroll(bar, online_scroll, 0);
            s_online_bar = bar;
            s_list_top_offset = bar_y + bar_h + 8;
        }
    }

    int row = 0;
    int head_px = 0, group_first = -1;
    const char *group = NULL;
    for (int i = 0; i < g.channel_count; ++i) {
        ChatChannel *channel = &g.channels[i];
        if ((!g.mobile_layout && channel->direct != g.direct_mode) ||
            (g.mobile_layout && s_chat_filter &&
             channel->direct != (s_chat_filter == 1)) ||
            !channel_matches(channel, query))
            continue;
        if (g.mobile_layout) {
            const char *name =
                channel->direct ? "Direct messages" : channel->guild_name;
            if (!group || strcmp(group, name) != 0) {
                group = name;
                group_first = i;
                char head[96];
                snprintf(head, sizeof(head), "%s  %.60s",
                         s_collapsed[i] ? "+" : "-",
                         name[0] ? name : "Rooms");
                bool can_add = !channel->direct &&
                               owned_guild(channel->guild_id) != NULL;
                add_button(g.channel_list, head, 8,
                           s_list_top_offset + row * 72 + head_px,
                           list_w - (can_add ? 72 : 16), 48,
                           on_category_clicked, (void *)(intptr_t)i,
                           BUTTON_TYPE_TEXT);
                if (can_add)
                    add_button(g.channel_list, "+", list_w - 56,
                               s_list_top_offset + row * 72 + head_px, 48, 48,
                               on_new_channel_clicked,
                               (void *)(intptr_t)channel->guild_id,
                               BUTTON_TYPE_TONAL);
                head_px += 48;
            }

            if (s_collapsed[group_first] && !(query && query[0]))
                continue;
        }
        int y = s_list_top_offset + row * 72 + head_px;
        bool unread = channel->unread_count > 0 && i != g.active_channel;
        if (i == g.active_channel)
            add_card(g.channel_list, 8, y + 4, list_w - 16, 64,
                     COLOR_SURFACE_HIGH, 20.0f);
        add_avatar(g.channel_list, channel->name, 16, y + 12, 48, channel->id);
        int chars = (list_w - 136) / 7;
        if (chars < 8)
            chars = 8;
        const char *preview = channel->last_message_preview[0]
                                  ? channel->last_message_preview
                                  : channel->topic;
        char text[180];
        snprintf(text, sizeof(text), "%.*s", chars, channel->name);
        add_label(g.channel_list, text, 76, y + 16, LABEL_STYLE_LABEL_MEDIUM,
                  g.body_font, COLOR_TEXT);

        size_t cut = strlen(preview);
        if (cut > (size_t)chars) {
            cut = (size_t)chars;
            while (cut && ((unsigned char)preview[cut] & 0xC0) == 0x80)
                --cut;
        }
        snprintf(text, sizeof(text), "%.*s%s", (int)cut, preview,
                 preview[cut] ? "\u2026" : "");
        add_label(g.channel_list, text, 76, y + 40, LABEL_STYLE_LABEL_SMALL,
                  g.small_font, unread ? COLOR_TEXT : COLOR_MUTED);
        add_label(g.channel_list, channel->last_message_time, list_w - 58,
                  y + 16, LABEL_STYLE_LABEL_SMALL, g.small_font,
                  unread ? COLOR_PRIMARY : COLOR_MUTED);
        if (unread) {
            add_card(g.channel_list, list_w - 36, y + 38, 22, 22,
                     COLOR_PRIMARY, 11.0f);
            snprintf(text, sizeof(text), "%d",
                     channel->unread_count > 99 ? 99 : channel->unread_count);
            add_label(g.channel_list, text, list_w - 29, y + 41,
                      LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_ON_PRIMARY);
        }
        g.channel_contexts[i].channel_index = i;

        AromaNode *button = add_button(g.channel_list, "", 0, y, list_w, 72,
                                       on_channel_selected,
                                       &g.channel_contexts[i],
                                       BUTTON_TYPE_TEXT);
        ++row;
    }
    int add_h = 0; /* desktop has no server headers, so list the buttons */
    if (!g.mobile_layout && !g.direct_mode && !query[0]) {
        for (int i = 0; i < g.guild_count; ++i) {
            if (!owned_guild(g.guilds[i].id))
                continue;
            char label[64];
            snprintf(label, sizeof(label), "+ Channel in %.18s",
                     g.guilds[i].name);
            add_button(g.channel_list, label, 8,
                       s_list_top_offset + row * 72 + head_px + 8 + add_h,
                       list_w - 16, 44, on_new_channel_clicked,
                       (void *)(intptr_t)g.guilds[i].id, BUTTON_TYPE_TONAL);
            add_h += 52;
        }
    }
    aroma_container_set_content_size(g.channel_list,
                                     dp(list_w),
                                     dp(s_list_top_offset + row * 72 + head_px +
                                        add_h + 80));
    if (row == 0 && head_px == 0) {
        bool people = g.mobile_layout ? s_chat_filter == 1 : g.direct_mode;
        bool searching = query && query[0];
        if (g.mobile_layout) {
            show_list_empty_state(list_w, searching);
        } else {
            add_label(g.channel_list,
                      searching ? "No matches. Try another search."
                      : people ? "No conversations yet."
                                      : "No channels yet.",
                      10, s_list_top_offset + 10,
                      LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
            if (!searching)
                add_button(g.channel_list,
                           people ? "Find people" : "Create a server", 8,
                           s_list_top_offset + 40, list_w - 16, 44,
                           people ? on_friends_clicked : on_new_room_clicked,
                           NULL, BUTTON_TYPE_TONAL);
            aroma_container_set_content_size(
                g.channel_list, dp(list_w), dp(s_list_top_offset + 96));
        }
    }
    if (g.mobile_nav_bar) {
        int unread_total = 0;
        for (int i = 0; i < g.channel_count; ++i) {
            if (i != g.active_channel && g.channels[i].unread_count > 0)
                unread_total += g.channels[i].unread_count;
        }
        aroma_navigation_bar_set_badge(g.mobile_nav_bar, 0, unread_total);
    }
    if (g.backend.ready)
        set_status(g.direct_mode ? "Direct messages" : "Channels");
}

 void update_header(void)
{
    bool compact_header = g.mobile_layout || g.chat_width < 460;
    int title_x = g.mobile_layout ? (g.chat_x + 52) : (g.chat_x + 14);
    int actions_x = g.header_actions_x > 0 ? g.header_actions_x
                                           : (g.screen_width - g.member_width - 8);

    if (g.header_prefix)
        aroma_node_set_hidden(g.header_prefix, true);

    if (g.active_channel < 0 || g.active_channel >= g.channel_count) {
        if (g.header_title)
            aroma_label_set_text(g.header_title, "Chats");
        if (g.header_topic) {
            aroma_label_set_text(g.header_topic,
                                 g.friend_count > 0
                                     ? "Start a chat with your friend."
                                     : "Add a friend to start chatting.");
            aroma_node_set_hidden(g.header_topic, g.mobile_layout);
        }
        if (g.invite_button)
            aroma_button_set_disabled(g.invite_button, true);
        return;
    }
    ChatChannel *channel = &g.channels[g.active_channel];
    if (g.invite_button)
        aroma_button_set_disabled(g.invite_button, channel->direct);

    if (g.header_title) {
        int title_available = actions_x - title_x - 10;
        if (title_available < 48)
            title_available = 48;
        int max_chars = title_available / 9;
        if (max_chars < 6)
            max_chars = 6;
        if (max_chars > 64)
            max_chars = 64;
        if ((int)strlen(channel->name) <= max_chars) {
            aroma_label_set_text(g.header_title, channel->name);
        } else {
            char title[80];
            snprintf(title, sizeof(title), "%.*s…", max_chars - 1,
                     channel->name);
            aroma_label_set_text(g.header_title, title);
        }
    }
    if (g.header_topic) {
        char topic_text[240];
        if (!channel->direct && channel->guild_name[0] && channel->topic[0])
            snprintf(topic_text, sizeof(topic_text), "%.96s · %.130s",
                     channel->guild_name, channel->topic);
        else if (!channel->direct && channel->guild_name[0])
            snprintf(topic_text, sizeof(topic_text), "%s · End-to-end encrypted", channel->guild_name);
        else if (channel->topic[0])
            snprintf(topic_text, sizeof(topic_text), "%s", channel->topic);
        else
            snprintf(topic_text, sizeof(topic_text), "End-to-end encrypted");

        bool show_topic =
            !g.mobile_layout && !compact_header && topic_text[0] &&
            g.chat_width >= 660;
        if (show_topic) {
            int available = actions_x - title_x - 10;
            int max_chars = available / 7;
            if (max_chars < 10)
                max_chars = 10;
            if (max_chars > 72)
                max_chars = 72;
            char topic[128];
            if ((int)strlen(topic_text) > max_chars)
                snprintf(topic, sizeof(topic), "%.*s…", max_chars - 1,
                         topic_text);
            else
                snprintf(topic, sizeof(topic), "%.120s", topic_text);
            aroma_label_set_text(g.header_topic, topic);
        } else {
            aroma_label_set_text(g.header_topic, "");
        }
        aroma_node_set_hidden(g.header_topic, !show_topic);
    }
}

 void update_composer_placeholder(void)
{
    hide_mention_nodes(false);
    if (g.active_channel < 0 || g.active_channel >= g.channel_count) {
        if (g.composer)
            aroma_textbox_set_placeholder(
                g.composer, g.friend_count > 0
                                ? "Open a chat to start typing"
                                : "Add a friend to start chatting");
        if (g.send_button)
            aroma_button_set_disabled(g.send_button, true);
        return;
    }
    ChatChannel *channel = &g.channels[g.active_channel];
    char placeholder[128];
    if (channel->voice)
        snprintf(placeholder, sizeof(placeholder),
                 "Voice channel — open Voice to connect");
    else if (g.reply_target_id > 0 && g.reply_target_channel == g.active_channel)
        snprintf(placeholder, sizeof(placeholder),
                 "Reply to %s in %s%s", g.reply_target_name,
                 channel->direct ? "" : "#", channel->name);
    else if (g.pending_attachment_count > 0)
        snprintf(placeholder, sizeof(placeholder),
                 "Message %s%s · %d file%s ready", channel->direct ? "" : "#",
                 channel->name, g.pending_attachment_count,
                 g.pending_attachment_count == 1 ? "" : "s");
    else
        snprintf(placeholder, sizeof(placeholder), "Message %s%s",
                 channel->direct ? "" : "#", channel->name);
    if (g.composer) {
        aroma_textbox_set_placeholder(g.composer, placeholder);
        aroma_ui_request_redraw(NULL);
    }
    if (g.search)
        aroma_search_bar_set_placeholder(g.search,
                                      g.direct_mode ? "Search people (Enter: messages)"
                                                    : "Search channels (Enter: messages)");
}

 void rebuild_members_panel(void)
{
    if (!g.members_list || (g.member_width <= 0 && !g.mobile_layout))
        return;
    aroma_node_remove_all_children(g.members_list);
    int list_w = g.members_list_width > 0 ? g.members_list_width
                                          : (g.member_width - 24);
    int y = 6;
    if (!g.backend.ready) {
        if (g.members_header)
            aroma_label_set_text(g.members_header, "Members");
        add_label(g.members_list,
                  "Members appear here after you join a server.", 12, y,
                  LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
        aroma_container_set_content_size(g.members_list, dp(list_w), dp(48));
        return;
    }

    int guild_id = 0;
    if (g.active_channel >= 0 && g.active_channel < g.channel_count &&
        !g.channels[g.active_channel].direct) {
        guild_id = g.channels[g.active_channel].guild_id;
    }
    if (guild_id < 1) {
        if (g.members_header)
            aroma_label_set_text(g.members_header, "Direct Chat");
        add_label(g.members_list,
                  g.active_channel >= 0 && g.active_channel < g.channel_count
                      ? g.channels[g.active_channel].topic
                      : "Private conversation",
                  12, 12, LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
        aroma_container_set_content_size(g.members_list, dp(list_w), dp(64));
        return;
    }

    char path[64];
    snprintf(path, sizeof(path), "/api/guilds/%d/members", guild_id);
    cJSON *root = p2p_request(&g.backend, "GET", path, NULL);
    const cJSON *items =
        root ? cJSON_GetObjectItemCaseSensitive(root, "members") : NULL;
    if (!cJSON_IsArray(items)) {
        cJSON_Delete(root);
        return;
    }
    int count = cJSON_GetArraySize(items);
    if (g.members_header) {
        char hdr[48];
        snprintf(hdr, sizeof(hdr), "Members · %d", count);
        aroma_label_set_text(g.members_header, hdr);
    }
    for (int i = 0; i < count && i < 24; ++i) {
        const cJSON *entry = cJSON_GetArrayItem(items, i);
        const cJSON *user = cJSON_GetObjectItemCaseSensitive(entry, "user");
        if (!cJSON_IsObject(user))
            continue;
        char name[48] = "";
        char presence[20] = "offline";
        char status[64] = "";
        if (!copy_json_text(name, sizeof(name), user, "displayName"))
            continue;
        (void)copy_json_text(presence, sizeof(presence), user, "presence");
        (void)copy_json_text(status, sizeof(status), user, "customStatus");
        bool is_owner =
            cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(entry, "owner"));
        uint32_t dot_color = COLOR_MUTED;
        if (strcmp(presence, "online") == 0)
            dot_color = COLOR_GREEN;
        else if (strcmp(presence, "idle") == 0)
            dot_color = COLOR_WARN;
        else if (strcmp(presence, "dnd") == 0)
            dot_color = COLOR_ERROR;

        add_avatar(g.members_list, name, 12, y, 38,
                   json_number(user, "id"));
        char label_name[64];
        snprintf(label_name, sizeof(label_name), "%.20s%s", name,
                 is_owner ? " ★" : "");
        add_label(g.members_list, label_name, 64, y + 1,
                  LABEL_STYLE_LABEL_MEDIUM, g.body_font, COLOR_TEXT);
        const char *sub = status[0] ? status : presence;
        char sub_short[48];
        snprintf(sub_short, sizeof(sub_short), "%.24s", sub);
        add_label(g.members_list, sub_short, 64, y + 23,
                  LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
        add_card(g.members_list, list_w - 24, y + 13, 8, 8, dot_color, 4.0f);
        y += 60;
    }
    cJSON_Delete(root);
    aroma_container_set_content_size(g.members_list, dp(list_w), dp(y + 8));
}


 void on_close_create_room(void *user_data)
{
    (void)user_data;
    aroma_bottom_sheet_hide(g.create_room_sheet);
}



 bool on_room_details_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (!g.room_details_sheet || g.active_channel < 0 ||
        g.active_channel >= g.channel_count)
        return true;
    ChatChannel *channel = &g.channels[g.active_channel];
    char title[80];
    char message[320];
    snprintf(title, sizeof(title), "%s%s",
             channel->direct ? "Conversation with " : "#",
             channel->name);
    snprintf(message, sizeof(message),
             "%s\n\nConversation history and membership sync with the chat service.",
             channel->topic);
    aroma_bottom_sheet_set_title(g.room_details_sheet, title);
    aroma_bottom_sheet_set_message(g.room_details_sheet, message);
    open_sheet(g.room_details_sheet);
    return true;
}


 void fill_pins(void)
{
    if (!s_pins || g.active_channel < 0 ||
        g.active_channel >= g.channel_count)
        return;
    aroma_node_remove_all_children(s_pins);
    ChatChannel *c = &g.channels[g.active_channel];
    add_label(s_pins, "Pinned messages", 0, 0, LABEL_STYLE_LABEL_MEDIUM,
              g.body_font, COLOR_PRIMARY);
    int y = 32;
    for (int i = c->message_count - 1; i >= 0; --i) {
        if (!c->messages[i].pinned)
            continue;
        char text[64];
        snprintf(text, sizeof(text), "%.32s", c->messages[i].name);
        add_label(s_pins, text, 0, y, LABEL_STYLE_LABEL_SMALL, g.small_font,
                  COLOR_MUTED);
        snprintf(text, sizeof(text), "%.36s", c->messages[i].text);
        add_label(s_pins, text, 0, y + 20, LABEL_STYLE_LABEL_SMALL,
                  g.body_font, COLOR_TEXT);
        y += 56;
    }
    if (y == 32)
        add_label(s_pins, "Nothing pinned yet", 0, y,
                  LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
    aroma_container_set_content_size(s_pins, dp(sheet_content_width()), dp(y + 16));
}


static bool normalize_room_name(char *output, size_t output_size,
                                const char *input)
{
    if (!input || !output || output_size < 4)
        return false;
    while (*input && isspace((unsigned char)*input))
        ++input;
    size_t length = strlen(input);
    while (length > 0 && isspace((unsigned char)input[length - 1]))
        --length;
    if (length < 2 || length + 1 > output_size || length > 99)
        return false;
    for (size_t i = 0; i < length; ++i) {
        unsigned char c = (unsigned char)input[i];
        if (c < 32 || c == 127)
            return false;
    }
    memcpy(output, input, length);
    output[length] = '\0';
    return true;
}

 bool on_create_room_submit(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (!g.create_room_name || !g.create_room_topic ||
        !g.create_room_sheet || !g.search || !g.section_label)
        return true;
    char name[100];
    const char *input = aroma_textbox_get_text(g.create_room_name);
    if (!normalize_room_name(name, sizeof(name), input)) {
        aroma_textbox_set_error(
            g.create_room_name, true,
            "Server names must be 2–100 printable characters.");
        return true;
    }
    aroma_textbox_set_error(g.create_room_name, false, NULL);
    for (int i = 0; i < g.guild_count; ++i) {
        if (strcasecmp(g.guilds[i].name, name) == 0) {
            aroma_textbox_set_error(g.create_room_name, true,
                                    "A server with this name already exists.");
            return true;
        }
    }

    const char *topic = aroma_textbox_get_text(g.create_room_topic);
    int channel_index = -1;
    if (g.backend.ready) {
        cJSON *body = cJSON_CreateObject();
        if (!body) {
            set_status("Could not prepare the server request.");
            return true;
        }
        cJSON_AddStringToObject(body, "name", name);
        cJSON_AddStringToObject(
            body, "description",
            topic && *topic ? topic : "A new server for your community.");
        cJSON_AddBoolToObject(body, "discoverable", true);
        cJSON *result = p2p_request(
            &g.backend, "POST", "/api/guilds", body);
        cJSON_Delete(body);
        if (!result) {
            aroma_textbox_set_error(g.create_room_name, true,
                                    p2p_error(&g.backend));
            return true;
        }
        int new_guild_id = json_number(result, "id");
        cJSON_Delete(result);
        if (!backend_load_channels()) {
            show_backend_error("Server created, but refresh failed");
            return true;
        }
        channel_index =
            find_channel_by_guild_and_name(new_guild_id, "general");
    } else {
        if (g.channel_count >= CHANNEL_LIMIT) {
            aroma_textbox_set_error(g.create_room_name, true,
                                    "You have reached the room limit.");
            return true;
        }
        channel_index = g.channel_count++;
        ChatChannel *channel = &g.channels[channel_index];
        memset(channel, 0, sizeof(*channel));
        snprintf(channel->name, sizeof(channel->name), "%s", name);
        snprintf(channel->topic, sizeof(channel->topic), "%s",
                 topic && *topic ? topic : "A new server for your community.");
        snprintf(channel->kind, sizeof(channel->kind), "text");
    }
    if (channel_index < 0) {
        set_status("The server was created but no channel was returned.");
        return true;
    }
    g.active_channel = channel_index;
    g.direct_mode = false;
    g.pending_attachment_count = 0;
    aroma_search_bar_set_text(g.search, "");
    aroma_bottom_sheet_hide(g.create_room_sheet);
    update_header();
    update_composer_placeholder();
    aroma_label_set_text(g.section_label, "CHANNELS");
    rebuild_channels();
    rebuild_messages();
    rebuild_members_panel();
    show_page(CHAT_PAGE_ROOMS);
    set_status("Server created");
    g.invite_url[0] = '\0';
    g.invite_url_channel = -1;
    return on_invite_clicked(NULL, NULL);
}

bool on_new_channel_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    if (!g.new_channel_sheet || !g.new_channel_name)
        return true;
    g.new_channel_guild = (int)(intptr_t)user_data;
    aroma_textbox_set_text(g.new_channel_name, "");
    aroma_textbox_set_error(g.new_channel_name, false, NULL);
    open_sheet(g.new_channel_sheet);
    return true;
}

bool on_create_channel_submit(AromaNode *node, void *user_data)
{
    (void)node;
    bool voice = (intptr_t)user_data != 0;
    cJSON *body = cJSON_CreateObject();
    if (!body || !g.new_channel_name) {
        cJSON_Delete(body);
        return true;
    }
    cJSON_AddStringToObject(body, "name",
                            aroma_textbox_get_text(g.new_channel_name));
    cJSON_AddStringToObject(body, "kind", voice ? "voice" : "text");
    char path[64];
    snprintf(path, sizeof(path), "/api/guilds/%d/channels",
             g.new_channel_guild);
    cJSON *result = p2p_request(&g.backend, "POST", path, body);
    cJSON_Delete(body);
    if (!result) {
        aroma_textbox_set_error(g.new_channel_name, true, p2p_error(&g.backend));
        return true;
    }
    int id = json_number(result, "id");
    cJSON_Delete(result);
    aroma_bottom_sheet_hide(g.new_channel_sheet);
    if (!backend_load_channels()) {
        show_backend_error("Channel created, but refresh failed");
        return true;
    }
    for (int i = 0; !voice && i < g.channel_count; ++i) {
        if (g.channels[i].id != id)
            continue;
        g.active_channel = i;
        g.direct_mode = false;
        g.pending_attachment_count = 0;
        update_header();
        update_composer_placeholder();
        rebuild_messages();
        rebuild_members_panel();
        show_page(CHAT_PAGE_ROOMS);
    }
    rebuild_channels();
    set_status(voice ? "Voice channel added" : "Channel added");
    return true;
}

 bool on_new_room_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (!g.create_room_name || !g.create_room_topic ||
        !g.create_room_sheet)
        return true;
    aroma_textbox_set_text(g.create_room_name, "");
    aroma_textbox_set_error(g.create_room_name, false, NULL);
    aroma_textbox_set_text(g.create_room_topic, "");
    aroma_textbox_set_error(g.create_room_topic, false, NULL);
    open_sheet(g.create_room_sheet);
    return true;
}


 void on_new_room_clicked_fab(void *user_data)
{
    (void)user_data;
    (void)on_open_channels_sheet(NULL, NULL);
}
