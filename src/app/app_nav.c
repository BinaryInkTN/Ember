#include "app_state.h"

 bool allow_hit(AromaNode *node, int x, int y, void *user_data)
{
    (void)node;
    (void)x;
    (void)y;
    (void)user_data;
    return true;
}


 bool block_keys(AromaEvent *event, void *user_data)
{
    (void)user_data;
    if (!s_locked)
        return viewer_key(event->data.key.key_code) || s_splash_on;
    uint32_t key = event->data.key.key_code;
    if (key >= '0' && key <= '9')
        lock_key((char)key);
    else if (key == 8 || key == 259 || key == 0xff08)
        lock_key('<');
    return true;
}


AromaNode *s_wipe;
static struct {
    int x, y, width, height;
    bool to_left;
} s_wipe_area;

static void wipe_step(AromaNode *node, float t, void *user_data)
{
    (void)user_data;
    AromaRect *r = aroma_node_get_rect(node);
    if (!r)
        return;
    int gone = (int)(s_wipe_area.width * t);
    r->x = s_wipe_area.x + (s_wipe_area.to_left ? 0 : gone);
    r->width = s_wipe_area.width - gone;
    aroma_node_invalidate(node);
    aroma_ui_request_redraw(NULL);
}

static void wipe_done(AromaNode *node, void *user_data)
{
    (void)user_data;
    aroma_node_set_hidden(node, true);
    aroma_ui_request_redraw(NULL);
}

 void animate_chat(bool opening)
{
    if (!s_wipe)
        return;
    aroma_animation_stop(s_wipe);

    s_wipe_area.x = g.mobile_layout ? 0 : dp(g.chat_x);
    s_wipe_area.y = g.mobile_layout ? 0 : dp(g.header_height);
    s_wipe_area.width = dp(g.mobile_layout ? g.screen_width : g.chat_width);
    s_wipe_area.height = dp(g.screen_height) - s_wipe_area.y;
    s_wipe_area.to_left = opening;
    AromaRect *r = aroma_node_get_rect(s_wipe);
    if (!r)
        return;
    r->y = s_wipe_area.y;
    r->height = s_wipe_area.height;
    wipe_step(s_wipe, 0.0f, NULL);
    aroma_node_set_hidden(s_wipe, false);
    AromaAnimation *anim = aroma_animation_start_custom(
        s_wipe, 0.0f, 1.0f, CHAT_ANIM_MS, wipe_step, NULL);
    if (!anim) {
        wipe_done(s_wipe, NULL);
        return;
    }
    aroma_animation_set_easing(anim, AROMA_EASE_OUT_CUBIC);
    aroma_animation_set_on_complete(anim, wipe_done);
}

 void on_mode_click(void *user_data)
{
    bool direct_mode = (intptr_t)user_data != 0;
    bool has_channel = false;
    for (int i = 0; i < g.channel_count; ++i) {
        if (g.channels[i].direct == direct_mode) {
            has_channel = true;
            break;
        }
    }
    if (g.direct_mode != direct_mode) {
        g.direct_mode = direct_mode;
        g.pending_attachment_count = 0;
        if (!has_channel)
            g.active_channel = -1;
        for (int i = 0; i < g.channel_count; ++i) {
            if (g.channels[i].direct == direct_mode) {
                g.active_channel = i;
                break;
            }
        }
        clear_reply_target();
        if (g.backend.ready && g.active_channel >= 0)
            (void)backend_mark_read(g.active_channel);
        update_header();
        update_composer_placeholder();
        rebuild_messages();
        rebuild_members_panel();
    }
    if (g.section_label)
        aroma_label_set_text(g.section_label,
                             g.direct_mode ? "DIRECT MESSAGES" : "ROOMS");
    if (g.channels_sheet_rooms_btn && g.channels_sheet_dms_btn) {
        set_button_type(g.channels_sheet_rooms_btn,
                              !g.direct_mode ? BUTTON_TYPE_TONAL
                                             : BUTTON_TYPE_TEXT);
        set_button_type(g.channels_sheet_dms_btn,
                              g.direct_mode ? BUTTON_TYPE_TONAL
                                            : BUTTON_TYPE_TEXT);
    }
    rebuild_channels();
    show_page(direct_mode ? CHAT_PAGE_DIRECT_MESSAGES : CHAT_PAGE_ROOMS);
}

 bool on_open_channels_sheet(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (!g.channels_sheet)
        return true;
    rebuild_channels();
    open_sheet(g.channels_sheet);
    return true;
}

 bool on_open_actions_sheet(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (!g.actions_sheet)
        return true;
    if (g.active_channel >= 0 && g.active_channel < g.channel_count) {
        ChatChannel *ch = &g.channels[g.active_channel];
        char hdr[96];
        snprintf(hdr, sizeof(hdr), "%s%s",
                 ch->direct ? "@" : (ch->voice ? "~" : "#"), ch->name);
        aroma_bottom_sheet_set_title(g.actions_sheet, hdr);
    }
    open_sheet(g.actions_sheet);
    return true;
}

 void on_channels_sheet_done(void *user_data)
{
    (void)user_data;
    if (g.channels_sheet)
        aroma_bottom_sheet_hide(g.channels_sheet);
}

 void on_channels_sheet_new_room(void *user_data)
{
    (void)user_data;
    if (g.channels_sheet)
        aroma_bottom_sheet_hide(g.channels_sheet);
    (void)on_new_room_clicked(NULL, NULL);
}

 void on_actions_sheet_done(void *user_data)
{
    (void)user_data;
    if (g.actions_sheet)
        aroma_bottom_sheet_hide(g.actions_sheet);
}

 void on_members_sheet_done(void *user_data)
{
    (void)user_data;
    if (g.members_sheet)
        aroma_bottom_sheet_hide(g.members_sheet);
}

 bool on_action_sheet_attach(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (g.actions_sheet)
        aroma_bottom_sheet_hide(g.actions_sheet);
    return on_attach_clicked(NULL, NULL);
}

bool on_action_sheet_gallery(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (g.actions_sheet)
        aroma_bottom_sheet_hide(g.actions_sheet);
    return on_gallery_clicked(NULL, NULL);
}

bool on_action_sheet_camera(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (g.actions_sheet)
        aroma_bottom_sheet_hide(g.actions_sheet);
    return on_camera_clicked(NULL, NULL);
}

 bool on_action_sheet_invite(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (g.actions_sheet)
        aroma_bottom_sheet_hide(g.actions_sheet);
    return on_invite_clicked(NULL, NULL);
}

 bool on_action_sheet_members(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (g.actions_sheet)
        aroma_bottom_sheet_hide(g.actions_sheet);
    rebuild_members_panel();
    if (g.members_sheet)
        open_sheet(g.members_sheet);
    return true;
}

 bool on_action_sheet_voice(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (g.actions_sheet)
        aroma_bottom_sheet_hide(g.actions_sheet);
    return on_call_clicked(NULL, NULL);
}

static bool on_sheet_mode_rooms(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    on_mode_click((void *)(intptr_t)0);
    return true;
}

static bool on_sheet_mode_dms(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    on_mode_click((void *)(intptr_t)1);
    return true;
}

 void on_mobile_nav_selected(AromaNode *bar, int index, void *user_data)
{
    (void)bar;
    (void)user_data;
    if (index == 0) {
        rebuild_channels();
        show_page(CHAT_PAGE_CHATS);
    } else if (index == 1) {
        (void)on_settings_clicked(NULL, NULL);
    }
}

 bool on_rooms_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    on_mode_click(user_data);
    return true;
}

 bool on_dms_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    on_mode_click((void *)(intptr_t)1);
    return true;
}

 bool on_activity_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    bool loaded = !g.backend.ready || backend_load_activity();
    if (loaded)
        populate_activity_list();
    show_page(CHAT_PAGE_ACTIVITY);
    if (!loaded)
        show_backend_error("Activity refresh failed");
    return true;
}

 bool on_settings_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    show_page(CHAT_PAGE_SETTINGS);
    return true;
}


 void on_filter_changed(AromaNode *node, int index, void *user_data)
{
    (void)node;
    (void)user_data;
    s_chat_filter = index;
    rebuild_channels();
    aroma_ui_request_redraw(NULL);
}

 void on_pull_refresh(void *user_data)
{
    (void)user_data;
    if (g.backend.ready && backend_load_channels())
        rebuild_channels();
    else if (g.backend.ready)
        show_backend_error("Refresh failed");
    aroma_pull_to_refresh_set_refreshing(s_refresh, false);
    aroma_ui_request_redraw(NULL);
}

 bool on_return_to_call(AromaNode *node, void *user_data)
{
    return on_call_clicked(node, user_data);
}

 bool on_info_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (g.active_channel >= 0 && g.active_channel < g.channel_count)
        aroma_bottom_sheet_set_title(s_info_sheet,
                                   g.channels[g.active_channel].name);
    fill_pins();
    open_sheet(s_info_sheet);
    return true;
}


 bool on_info_action(AromaNode *node, void *user_data)
{
    (void)node;
    close_sheets();
    switch ((int)(intptr_t)user_data) {
    case 0: return on_call_clicked(NULL, NULL);
    case 1: return on_action_sheet_members(NULL, NULL);
    case 2: return on_invite_clicked(NULL, NULL);
    case 3: return on_friends_clicked(NULL, NULL);
    case 4: return on_unfriend_chat(NULL, NULL);
    default: return true;
    }
}

 bool on_new_find_people(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    aroma_bottom_sheet_hide(g.channels_sheet);
    return on_friends_clicked(NULL, NULL);
}

 bool on_back_to_chats(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    rebuild_channels();
    show_page(CHAT_PAGE_CHATS);
    animate_chat(false);
    return true;
}

 void show_page(ChatPage page)
{
    if (page < CHAT_PAGE_ROOMS || page >= CHAT_PAGE_COUNT)
        return;
    g.current_page = page;
    hide_mention_nodes(true);
    for (int i = 0; i < CHAT_PAGE_COUNT; ++i)
        set_page_nodes_hidden((ChatPage)i, true);

    ChatPage visible_page =
        page == CHAT_PAGE_ROOMS || page == CHAT_PAGE_DIRECT_MESSAGES
            ? CHAT_PAGE_ROOMS
            : page;
    set_page_nodes_hidden(visible_page, false);
    if (s_call_bar)
        aroma_node_set_hidden(s_call_bar,
                              !(g.in_voice && page == CHAT_PAGE_CHATS));
    close_sheets();
    if (s_rail_new_server)
        aroma_node_set_hidden(s_rail_new_server, g.direct_mode);
    if (s_list_new_server)
        aroma_node_set_hidden(s_list_new_server,
                              g.direct_mode || visible_page != CHAT_PAGE_ROOMS);
    if (g.invite_button)
        aroma_node_set_hidden(g.invite_button,
                              g.direct_mode || visible_page != CHAT_PAGE_ROOMS);

    bool show_chat_actions = !g.mobile_layout || page == CHAT_PAGE_CHATS;
    if (s_header_call_button)
        aroma_node_set_hidden(s_header_call_button,
                              (page != CHAT_PAGE_ROOMS &&
                               page != CHAT_PAGE_DIRECT_MESSAGES) ||
                                  g.active_channel < 0);
    if (s_header_more_button)
        aroma_node_set_hidden(s_header_more_button, !show_chat_actions);
    if (s_header_info_button)
        aroma_node_set_hidden(s_header_info_button, !show_chat_actions);

    if (g.reply_banner) {
        bool conversation_page = page == CHAT_PAGE_ROOMS ||
                                 page == CHAT_PAGE_DIRECT_MESSAGES;
        bool visible = conversation_page && g.reply_target_id > 0 &&
                       g.reply_target_channel == g.active_channel;
        aroma_node_set_hidden(g.reply_banner, !visible);
    }
    rebuild_attach_queue();
    if (visible_page == CHAT_PAGE_ROOMS) {
        if (g.header_prefix)
            aroma_node_set_hidden(g.header_prefix, true);
        if (g.chat_width < 660 && g.header_topic)
            aroma_node_set_hidden(g.header_topic, true);
        if (g.mobile_layout || g.chat_width < 460) {
            if (g.header_attach_button)
                aroma_node_set_hidden(g.header_attach_button, true);
        }
    }

    if (g.mobile_nav_bar) {
        bool in_chat = page == CHAT_PAGE_ROOMS ||
                       page == CHAT_PAGE_DIRECT_MESSAGES;
        aroma_node_set_hidden(g.mobile_nav_bar, g.mobile_layout && in_chat);
        int nav_idx = 0;
        if (page == CHAT_PAGE_SETTINGS)
            nav_idx = 1;
        aroma_navigation_bar_set_selected(g.mobile_nav_bar, nav_idx);
    }

    for (int i = 0; i < CHAT_PAGE_COUNT; ++i) {
        AromaNode *button = g.navigation_buttons[i];
        if (!button)
            continue;
        bool selected = i == page;
        set_button_type(button, selected ? BUTTON_TYPE_TONAL
                                               : BUTTON_TYPE_TEXT);
        if (selected)
            set_button_colors(button, COLOR_PRIMARY_CONTAINER, COLOR_PRIMARY_DARK);
        else

            set_button_colors(button, COLOR_RAIL, COLOR_PRIMARY);
    }
    if (page == CHAT_PAGE_ACTIVITY && s_clear_activity)
        aroma_node_set_hidden(s_clear_activity, g_activity_count == 0);
    if (page == CHAT_PAGE_ACTIVITY && g.activity_status) {
        char activity_status[48];
        snprintf(activity_status, sizeof(activity_status), "%d recent updates",
                 g_activity_count);
        aroma_label_set_text(g.activity_status, activity_status);
    }
    if (page == CHAT_PAGE_SETTINGS && g.settings_presence) {
        static const char *const presence_labels[] = {
            "Available", "Busy", "Away"
        };
        const uint32_t presence_colors[] = {
            COLOR_GREEN, COLOR_WARN, COLOR_MUTED
        };
        aroma_label_set_text(g.settings_presence,
                             presence_labels[g.presence]);
        aroma_label_set_color(g.settings_presence,
                              presence_colors[g.presence]);
    }
    if (g.sidebar_presence) {
        static const char *const presence_labels[] = {
            "Available", "Busy", "Away"
        };
        const uint32_t presence_colors[] = {
            COLOR_GREEN, COLOR_WARN, COLOR_MUTED
        };
        aroma_label_set_text(g.sidebar_presence,
                             presence_labels[g.presence]);
        aroma_label_set_color(g.sidebar_presence,
                              presence_colors[g.presence]);
        if (g.sidebar_presence_dot)
            aroma_card_set_colors(g.sidebar_presence_dot,
                                  presence_colors[g.presence], 0);
    }
    if (page == CHAT_PAGE_SETTINGS && g.settings_account) {
        char account[320];
        if (g.test_mode)
            snprintf(account, sizeof(account),
                     "Test mode · backend unavailable");
        else
            snprintf(account, sizeof(account), "%s",
                     g.backend.ready ? g.account_display_name
                                     : "Not set up yet");
        aroma_label_set_text(g.settings_account, account);
    }
    if (s_notifications_button)
        set_button_icon(s_notifications_button,
                        g.notifications_enabled
                            ? AROMA_ICON_NOTIFICATIONS
                            : AROMA_ICON_NOTIFICATIONS_OFF,
                        "Toggle notifications");
    if (page == CHAT_PAGE_SETTINGS && g.settings_notifications)
        aroma_label_set_text(g.settings_notifications,
                             g.notifications_enabled ? "On" : "Off");
    if (page == CHAT_PAGE_VOICE) {
        if (!g.backend.ready)
            set_status("Voice preview");
        else if (g.in_voice) {
            char text[96];
            snprintf(text, sizeof(text), "Connected to voice · %s",
                     g.voice_channel_name);
            set_status(text);
        } else
            set_status("Voice ready");
    } else if (page == CHAT_PAGE_ACTIVITY)
        set_status("Activity");
    else if (page == CHAT_PAGE_DISCOVER)
        set_status("Discover communities");
    else if (page == CHAT_PAGE_SETTINGS)
        set_status("Your preferences");
    else
        set_status(g.direct_mode ? "Direct messages" : "Chats");
}

 void open_activity_channel(int channel_index)
{
    if (channel_index < 0 || channel_index >= g.channel_count)
        return;
    ChatChannel *channel = &g.channels[channel_index];
    g.active_channel = channel_index;
    g.direct_mode = channel->direct;
    g.pending_attachment_count = 0;
    if (g.backend.ready)
        (void)backend_mark_read(channel_index);
    update_header();
    update_composer_placeholder();
    rebuild_channels();
    rebuild_members_panel();
    if (channel->voice) {
        (void)on_call_clicked(NULL, NULL);
        return;
    }
    rebuild_messages();
    show_page(g.direct_mode ? CHAT_PAGE_DIRECT_MESSAGES : CHAT_PAGE_ROOMS);
}

static bool on_activity_open(AromaNode *node, void *user_data)
{
    (void)node;
    ActivityContext *context = user_data;
    if (context)
        open_activity_channel(context->channel_index);
    return true;
}

static void set_presence(void *user_data)
{
    intptr_t presence = (intptr_t)user_data;
    if (presence < 0 || presence > 2)
        return;
    int previous_presence = g.presence;
    g.presence = (int)presence;
    if (!backend_update_preferences()) {
        g.presence = previous_presence;
        show_backend_error("Presence was not saved");
        return;
    }
    show_page(CHAT_PAGE_SETTINGS);
    set_status(g.backend.ready ? "Presence saved" : "Presence updated locally");
}

 bool on_set_presence(AromaNode *node, void *user_data)
{
    (void)node;
    set_presence(user_data);
    return true;
}

 bool on_toggle_notifications(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    bool previous_value = g.notifications_enabled;
    g.notifications_enabled = !g.notifications_enabled;
    if (!backend_update_preferences()) {
        g.notifications_enabled = previous_value;
        show_backend_error("Notification preference was not saved");
        return true;
    }
    show_page(CHAT_PAGE_SETTINGS);
    set_status(g.backend.ready ? "Notification preference saved"
                               : "Notification preference updated locally");
    return true;
}

 bool on_nuclear_delete(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    uint64_t now = monotonic_ms();
    if (s_nuclear_armed_at == 0 ||
        now - s_nuclear_armed_at >= DELETE_CONFIRM_MS) {
        s_nuclear_armed_at = now;
        if (s_nuclear_button)
            aroma_button_set_label(s_nuclear_button, "Tap again to confirm");
        set_status("Tap again within 4 seconds to delete everything.");
        aroma_ui_request_redraw(NULL);
        return true;
    }
    s_nuclear_armed_at = 0;
    if (s_nuclear_button)
        aroma_button_set_label(s_nuclear_button, "Delete everything");

    if (voice_note_recording()) {
        voice_note_cancel();
        set_button_icon(g.mic_button, AROMA_ICON_MIC, "Record voice message");
    }
    stop_player();
    if (g.in_voice)
        (void)backend_leave_voice();
    if (g.media_io) {
        media_io_destroy(g.media_io);
        g.media_io = NULL;
    }
    if (g.rtc) {
        aroma_webrtc_destroy(g.rtc);
        g.rtc = NULL;
    }

    if (!p2p_factory_reset(&g.backend)) {
        set_status("Could not wipe local data.");
        return true;
    }
#ifdef __ANDROID__
    android_clear_sensitive_cache();
#endif

    g.backend.ready = false;
    g.test_mode = false;
    g.current_user_id = 0;
    g.account_display_name[0] = '\0';
    g.channel_count = 0;
    g.guild_count = 0;
    g.friend_count = 0;
    g.blocked_count = 0;
    g.incoming_count = 0;
    g.outgoing_count = 0;
    g.active_channel = -1;
    g.pending_attachment_count = 0;
    g.invite_url[0] = '\0';
    g.invite_url_channel = -1;
    free(g.local_video_rgba);
    free(g.remote_video_rgba);
    g.local_video_rgba = NULL;
    g.remote_video_rgba = NULL;

    if (g.sidebar_account_name)
        aroma_label_set_text(g.sidebar_account_name, "Not set up");
    if (g.composer)
        aroma_textbox_set_text(g.composer, "");
    if (g.search)
        aroma_search_bar_set_text(g.search, "");
    if (g.account_name)
        aroma_textbox_set_text(g.account_name, "");
    if (g.account_username)
        aroma_textbox_set_text(g.account_username, "");
    if (g.account_about)
        aroma_textbox_set_text(g.account_about, "");

    close_sheets();
    rebuild_channels();
    rebuild_messages();
    rebuild_members_panel();
    populate_activity_list();
    update_header();
    update_composer_placeholder();
    set_auth_status("", false);
    show_page(CHAT_PAGE_ROOMS);
    show_auth_page();
    char passcode_file[700];
    pin_path(passcode_file, sizeof(passcode_file));
    unlink(passcode_file);
    strncat(passcode_file, ".skip",
            sizeof(passcode_file) - strlen(passcode_file) - 1);
    unlink(passcode_file);
    lock_show();
    set_status("Everything deleted. Set up a new profile to continue.");
    aroma_ui_request_redraw(NULL);
    return true;
}

 bool on_change_presence(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    open_sheet(s_presence_sheet);
    return true;
}


 void populate_activity_list(void)
{
    if (!g.activity_list)
        return;
    aroma_node_remove_all_children(g.activity_list);
    int width = g.screen_width - g.rail_width;
    bool compact = width < 560;
    int row_height = compact ? 92 : 84;
    AromaNode *chunk = NULL;
    int card_height = compact ? 82 : 74;
    for (int i = 0; i < g_activity_count; ++i) {
        AromaNode *box = list_box(g.activity_list, &chunk, width, 12);
        int y = i * row_height + 6;
        add_card(box, 4, y, width - 36, card_height,
                 COLOR_SURFACE, 10.0f);
        add_label(box, g_activity_contexts[i].title, 16, y + 8,
                  LABEL_STYLE_LABEL_MEDIUM, g.body_font, COLOR_TEXT);
        char detail[80];
        snprintf(detail, sizeof(detail), "%.*s",
                 compact ? 26 : 52, g_activity_contexts[i].detail);
        add_label(box, detail, 16, y + 28,
                  LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
        add_label(box, g_activity_contexts[i].time, 16, y + 50,
                  LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
        int button_x = width - (compact ? 96 : 124);
        if (button_x < 100)
            button_x = 100;
        AromaNode *button = add_icon_button(
            box, AROMA_ICON_OPEN_IN_NEW, "Open conversation",
            button_x, y + (compact ? 30 : 16), 44, on_activity_open,
            &g_activity_contexts[i], BUTTON_TYPE_TEXT);
    }
    if (g_activity_count == 0)
        add_label(g.activity_list, "No recent activity yet.", 16, 12,
                  LABEL_STYLE_LABEL_MEDIUM, g.body_font, COLOR_MUTED);
    if (g_activity_count == 0)
        add_button(g.activity_list, "Go to chats", 16, 48, 160, 44,
                   on_rooms_clicked, NULL, BUTTON_TYPE_TONAL);
    if (s_clear_activity && g.current_page == CHAT_PAGE_ACTIVITY)
        aroma_node_set_hidden(s_clear_activity, g_activity_count == 0);
    aroma_container_set_content_size(g.activity_list, dp(width - 24),
                                     dp(g_activity_count ? g_activity_count * row_height + 12
                                                         : 104));
    if (g.activity_status) {
        char status[48];
        snprintf(status, sizeof(status), "%d recent updates",
                 g_activity_count);
        aroma_label_set_text(g.activity_status, status);
    }
}

static bool on_clear_activity(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    cJSON *result =
        p2p_request(&g.backend, "DELETE", "/api/activity", NULL);
    if (!result) {
        show_backend_error("Activity was not cleared");
        return true;
    }
    cJSON_Delete(result);
    g_activity_count = 0;
    populate_activity_list();
    show_page(CHAT_PAGE_ACTIVITY);
    aroma_ui_request_redraw(NULL);
    return true;
}

 void build_activity_page(void)
{
    g.captured_page = CHAT_PAGE_ACTIVITY;
    add_page_heading("Activity",
                     "Mentions and replies",
                     CHAT_PAGE_ACTIVITY);
    s_clear_activity = add_button(g.root, "Clear all", g.screen_width - 116,
                                  7, 104, 44, on_clear_activity, NULL,
                                  BUTTON_TYPE_TEXT);
    const int page_x = g.rail_width;
    int width = g.screen_width - page_x;
    int list_height = g.screen_height - g.nav_bar_height - 92;
    if (list_height < 100)
        list_height = 100;
    g.activity_list = aroma_container_create(
        g.root, page_x + 12, 64, width - 24, list_height);
    if (!g.activity_list) {
        fprintf(stderr, "Failed to create the activity list\n");
        return;
    }
    capture_root_node(g.root, g.activity_list);
    make_scrollable(g.activity_list);
    aroma_container_set_scroll_direction(g.activity_list,
                                         AROMA_SCROLL_VERTICAL);
    aroma_container_set_clip_children(g.activity_list, true);
    populate_activity_list();
    if (g.screen_height >= 440)
        g.activity_status = add_label(g.root, "Recent activity",
                                      page_x + 18,
                                      g.screen_height - g.nav_bar_height - 20,
                                      LABEL_STYLE_LABEL_SMALL, g.small_font,
                                      COLOR_MUTED);
    set_page_nodes_hidden(CHAT_PAGE_ACTIVITY, true);
}

static AromaNode *s_settings_list;
static int s_settings_width;

static void fill_settings(const char *query);

static bool on_blocked_users_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    open_blocked_users_sheet();
    return true;
}

static bool on_toggle_aec(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    g.aec_enabled = !g.aec_enabled;
    aec_set_enabled(g.aec_enabled);
    fill_settings("");
    set_status(g.aec_enabled ? "Echo cancellation enabled"
                             : "Echo cancellation disabled");
    return true;
}

static bool on_toggle_ns(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    g.ns_enabled = !g.ns_enabled;
    ns_set_enabled(g.ns_enabled);
    fill_settings("");
    set_status(g.ns_enabled ? "Noise suppression enabled"
                            : "Noise suppression disabled");
    return true;
}

static bool on_toggle_default_earpiece(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    g.earpiece_enabled = !g.earpiece_enabled;
    if (g.in_voice)
        android_audio_set_earpiece(g.earpiece_enabled);
    fill_settings("");
    set_status(g.earpiece_enabled ? "Default route: earpiece"
                                  : "Default route: speaker");
    return true;
}

#if !defined(__ANDROID__) && !defined(__EMSCRIPTEN__) && !defined(_WIN32)
static AromaNode *s_audio_dev_sheet;
static AromaNode *s_audio_dev_list;
static bool s_audio_dev_is_input;

static bool on_select_audio_dev(AromaNode *node, void *user_data)
{
    (void)node;
    int idx = (int)(intptr_t)user_data;
    if (s_audio_dev_is_input) {
        audio_input_select(idx);
        set_status(audio_input_selected_desc());
    } else {
        audio_output_select(idx);
        set_status(audio_output_selected_desc());
    }
    if (s_audio_dev_sheet)
        aroma_bottom_sheet_hide(s_audio_dev_sheet);
    fill_settings("");
    return true;
}

static void open_audio_dev_picker(bool is_input)
{
    s_audio_dev_is_input = is_input;
    audio_devices_refresh_async();
    if (!s_audio_dev_sheet) {
        s_audio_dev_sheet = make_sheet(
            is_input ? "Input device" : "Output device",
            "Choose an audio device", 320, "Close");
        if (!s_audio_dev_sheet)
            return;
        AromaNode *area =
            aroma_bottom_sheet_get_content_area(s_audio_dev_sheet);
        if (!area)
            return;
        int w = g.screen_width - 48;
        if (w > 340) w = 340;
        if (w < 200) w = 200;
        s_audio_dev_list = aroma_container_create(area, 0, 0, w, 240);
        if (s_audio_dev_list) {
            make_scrollable(s_audio_dev_list);
            aroma_container_set_scroll_direction(s_audio_dev_list,
                                                 AROMA_SCROLL_VERTICAL);
            aroma_container_set_clip_children(s_audio_dev_list, true);
        }
    }
    aroma_bottom_sheet_set_title(
        s_audio_dev_sheet, is_input ? "Input device" : "Output device");
    if (s_audio_dev_list) {
        aroma_node_remove_all_children(s_audio_dev_list);
        int w = g.screen_width - 56;
        if (w > 332) w = 332;
        if (w < 192) w = 192;
        int count = is_input ? audio_input_count() : audio_output_count();
        int sel = is_input ? audio_input_selected_index()
                           : audio_output_selected_index();
        int y = 0;
        add_button(s_audio_dev_list, "System default", 0, y, w, 46,
                   on_select_audio_dev, (void *)(intptr_t)-1,
                   sel == -1 ? BUTTON_TYPE_FILLED : BUTTON_TYPE_TONAL);
        y += 54;
        for (int i = 0; i < count; ++i) {
            const char *desc = is_input ? audio_input_desc_at(i)
                                        : audio_output_desc_at(i);
            char label[48];
            snprintf(label, sizeof(label), "%.40s%s",
                     desc, strlen(desc) > 40 ? "..." : "");
            add_button(s_audio_dev_list, label, 0, y, w, 46,
                       on_select_audio_dev, (void *)(intptr_t)i,
                       sel == i ? BUTTON_TYPE_FILLED : BUTTON_TYPE_TONAL);
            y += 54;
        }
        aroma_container_set_content_size(s_audio_dev_list, dp(w), dp(y));
        aroma_container_set_scroll(s_audio_dev_list, 0, 0);
    }
    open_sheet(s_audio_dev_sheet);
}

static bool on_cycle_input_dev(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    open_audio_dev_picker(true);
    return true;
}

static bool on_cycle_output_dev(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    open_audio_dev_picker(false);
    return true;
}
#endif

enum { SET_ACCOUNT, SET_PRESENCE, SET_NOTIFY, SET_THEME, SET_AEC, SET_NS,
#ifdef __ANDROID__
       SET_EARPIECE,
#elif !defined(__EMSCRIPTEN__) && !defined(_WIN32)
       SET_INPUT_DEV, SET_OUTPUT_DEV,
#endif
       SET_PASSCODE, SET_BIOMETRIC, SET_BLOCKED, SET_GUIDELINES, SET_PRIVACY,
       SET_CHILD_SAFETY, SET_SUPPORT, SET_CREDITS, SET_ERASE,
       SET_COUNT };
static const struct { const char *title, *words, *icon; int group; } SETTINGS[] = {
    {"Friends", "profile account name", "\xee\x9f\xbb", 0},
    {"Presence", "status available busy away", "\xee\x9f\xbd", 0},
    {"Notifications", "alerts sound mute", "\xee\x9f\xb4", 1},
    {"Theme", "color colour appearance display dark light", "\xee\x90\x8a", 1},
    {"Echo cancellation", "audio voice call aec speex", "\xee\x80\xa9", 2},
    {"Noise suppression", "audio voice mic rnnoise filter", "\xee\x80\xab", 2},
#ifdef __ANDROID__
    {"Earpiece audio", "audio call speaker route android", "\xee\x98\x9d", 2},
#elif !defined(__EMSCRIPTEN__) && !defined(_WIN32)
    {"Input device", "audio microphone mic input linux pulse", "\xee\x80\xa9", 2},
    {"Output device", "audio speaker headphones output linux pulse", "\xee\x81\x90", 2},
#endif
    {"App passcode", "security lock pin password", "\xee\xa2\x97", 3},
    {"Biometric unlock", "security fingerprint lock", "\xee\xa4\x8d", 3},
    {"Blocked users", "safety abuse moderation block report privacy", "\xee\xa1\xb2", 3},
    {"Community guidelines", "terms rules conduct abuse report legal", "\xee\xa2\x8e", 4},
    {"Privacy policy", "data privacy policy legal tracking", "\xee\xa2\x97", 4},
    {"Child safety", "csae csam minors abuse standards report legal", "\xee\xa1\xb2", 4},
    {"Help & support", "help support issues feedback bug report", "\xee\x9f\xbb", 4},
    {"Credits", "libraries licenses open source attribution opus speex rnnoise tor sqlite", "\xee\xa2\x8e", 4},
    {"Delete everything", "reset erase wipe data danger", "\xee\xa1\xb2", 5},
};

static const struct { const char *name, *role; } CREDITS[] = {
    {"AromaUI", "UI framework (MIT)"},
    {"Opus", "Voice codec (BSD-3)"},
    {"SpeexDSP", "Echo cancellation (BSD-3)"},
    {"RNNoise", "Noise suppression (BSD-3)"},
    {"quirc", "QR decoder (ISC)"},
    {"SQLite3", "Database (Public Domain)"},
    {"Tor", "Onion routing (BSD-3)"},
    {"cJSON", "JSON parser (MIT)"},
    {"stb_image", "Image loader (MIT)"},
    {"FreeType", "Font engine (FTL)"},
    {"X25519 + ChaCha20-Poly1305", "E2EE (RFC 7748/8439)"},
};
#define CREDIT_COUNT ((int)(sizeof(CREDITS) / sizeof(CREDITS[0])))

static bool setting_matches(int i, const char *query)
{
    size_t n = strlen(query);
    const char *texts[] = {SETTINGS[i].title, SETTINGS[i].words};
    for (int t = 0; n && t < 2; ++t)
        for (const char *p = texts[t]; *p; ++p)
            if (!strncasecmp(p, query, n))
                return true;
    return !n;
}


static void fill_settings(const char *query)
{
    AromaNode *list = s_settings_list;
    aroma_node_remove_all_children(list);
    g.settings_account = g.settings_presence = g.settings_notifications = NULL;
    s_theme_segments = s_notifications_button = s_nuclear_button = NULL;
    s_pin_status = s_pin_button = s_fp_status = NULL;

    bool shown[SET_COUNT];
    for (int i = 0; i < SET_COUNT; ++i)
        shown[i] = setting_matches(i, query);
    char pin_file[700];
    pin_path(pin_file, sizeof(pin_file));
    const int x = 4, w = s_settings_width;
    int y = 4, found = 0;
    for (int i = 0; i < SET_COUNT; ++i) {
        if (!shown[i])
            continue;
        bool first = !found || i == 0, last = true;
        for (int j = i - 1; j >= 0; --j)
            if (shown[j]) {
                first = SETTINGS[j].group != SETTINGS[i].group;
                break;
            }
        for (int j = i + 1; j < SET_COUNT; ++j)
            if (shown[j]) {
                last = SETTINGS[j].group != SETTINGS[i].group;
                break;
            }
        ++found;
        int h = i == SET_THEME ? 124
              : i == SET_CREDITS ? (62 + CREDIT_COUNT * 40)
              : i == SET_ERASE ? 132
              : 72;
        add_bubble(list, x, y, w, h, COLOR_SURFACE_HIGH, first || last ? 24.0f : 4.0f);
        if (first && !last)
            add_bubble(list, x, y + h / 2, w, h - h / 2, COLOR_SURFACE_HIGH, 4.0f);
        if (last && !first)
            add_bubble(list, x, y, w, h / 2, COLOR_SURFACE_HIGH, 4.0f);
        add_label(list, SETTINGS[i].icon, x + 20,
                  y + (i == SET_THEME ? 12 : 22),  LABEL_STYLE_LABEL_LARGE,
                  g.icon_font, i == SET_ERASE ? COLOR_ERROR : COLOR_PRIMARY);
        add_label(list, SETTINGS[i].title, x + 60, y + 14,
                  LABEL_STYLE_LABEL_MEDIUM, g.body_font, COLOR_TEXT);

        char value[320] = "";
        uint32_t color = COLOR_MUTED;
        bool (*action)(AromaNode *, void *) = NULL;
        if (i == SET_ACCOUNT) {
            snprintf(value, sizeof(value), "%s",
                     g.test_mode ? "Test mode" : g.backend.ready
                         ? g.account_display_name : "Not set up yet");
            action = on_friends_clicked;
        } else if (i == SET_PRESENCE) {
            snprintf(value, sizeof(value), "%s",
                     g.presence == 0 ? "Available" : g.presence == 1 ? "Busy" : "Away");
            action = on_change_presence;
        } else if (i == SET_NOTIFY) {
            snprintf(value, sizeof(value), "%s", g.notifications_enabled ? "On" : "Off");
            action = on_toggle_notifications;
        } else if (i == SET_AEC) {
            snprintf(value, sizeof(value), "%s", g.aec_enabled ? "On" : "Off");
            action = on_toggle_aec;
        } else if (i == SET_NS) {
            snprintf(value, sizeof(value), "%s", g.ns_enabled ? "On" : "Off");
            action = on_toggle_ns;
#ifdef __ANDROID__
        } else if (i == SET_EARPIECE) {
            snprintf(value, sizeof(value), "%s",
                     g.earpiece_enabled ? "Earpiece" : "Speaker");
            action = on_toggle_default_earpiece;
#elif !defined(__EMSCRIPTEN__) && !defined(_WIN32)
        } else if (i == SET_INPUT_DEV) {
            snprintf(value, sizeof(value), "%s", audio_input_selected_desc());
            action = on_cycle_input_dev;
        } else if (i == SET_OUTPUT_DEV) {
            snprintf(value, sizeof(value), "%s", audio_output_selected_desc());
            action = on_cycle_output_dev;
#endif
        } else if (i == SET_PASSCODE) {
            snprintf(value, sizeof(value), "%s",
                     access(pin_file, F_OK) == 0 ? "On" : "Off");
            action = on_set_passcode;
        } else if (i == SET_BIOMETRIC) {
            snprintf(value, sizeof(value), "%s", fp_enabled() ? "On" : "Off");
            action = on_toggle_fingerprint;
        } else if (i == SET_BLOCKED) {
            if (g.blocked_count == 1)
                snprintf(value, sizeof(value), "1 person blocked");
            else if (g.blocked_count > 1)
                snprintf(value, sizeof(value), "%d people blocked",
                         g.blocked_count);
            else
                snprintf(value, sizeof(value), "Manage blocked people");
            action = on_blocked_users_clicked;
        } else if (i == SET_GUIDELINES) {
            snprintf(value, sizeof(value), "Rules and prohibited content");
            action = on_open_community_guidelines;
        } else if (i == SET_PRIVACY) {
            snprintf(value, sizeof(value), "How Ember handles your data");
            action = on_open_privacy_policy;
        } else if (i == SET_CHILD_SAFETY) {
            snprintf(value, sizeof(value), "CSAE/CSAM standards & reporting");
            action = on_open_child_safety;
        } else if (i == SET_SUPPORT) {
            snprintf(value, sizeof(value), "Report a problem or get help");
            action = on_open_support;
        } else if (i == SET_CREDITS) {
            snprintf(value, sizeof(value), "Open-source libraries & cryptography");
        } else if (i == SET_ERASE) {
            snprintf(value, sizeof(value), "Removes profile, chats and files");
        }
        AromaNode *summary = value[0]
            ? add_label(list, value, x + 60, y + 40, LABEL_STYLE_LABEL_SMALL,
                        g.small_font, color)
            : NULL;
        if (i == SET_ACCOUNT)
            g.settings_account = summary;
        else if (i == SET_PRESENCE)
            g.settings_presence = summary;
        else if (i == SET_NOTIFY)
            g.settings_notifications = summary;
        else if (i == SET_PASSCODE)
            s_pin_status = summary;
        else if (i == SET_BIOMETRIC)
            s_fp_status = summary;

        if (action) {
            add_button(list, "", x, y, w, h, action, NULL, BUTTON_TYPE_TEXT);
        } else if (i == SET_THEME) {
            const char *names[PALETTE_COUNT];
            for (int p = 0; p < PALETTE_COUNT; ++p)
                names[p] = PALETTES[p].name;
            s_theme_segments = aroma_segmented_create_ex(
                list, x + 12, y + 56, w - 24, 48, names, PALETTE_COUNT, false);
            if (s_theme_segments) {
                aroma_segmented_set_font(s_theme_segments, g.small_font);
                aroma_segmented_set_selected(s_theme_segments, s_palette);
                aroma_segmented_set_on_change(s_theme_segments,
                                              on_theme_select, NULL);
                aroma_segmented_setup_events(s_theme_segments,
                                             aroma_ui_request_redraw, NULL);
            }
        } else if (i == SET_CREDITS) {
            int cy = y + 60;
            for (int c = 0; c < CREDIT_COUNT; ++c) {
                add_label(list, CREDITS[c].name, x + 60, cy,
                          LABEL_STYLE_LABEL_SMALL, g.body_font, COLOR_TEXT);
                add_label(list, CREDITS[c].role, x + 60, cy + 18,
                          LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
                cy += 40;
            }
        } else if (i == SET_ERASE) {
            s_nuclear_button = add_button(
                list, "Delete everything", x + 60, y + 72, w - 76, 48,
                on_nuclear_delete, NULL, BUTTON_TYPE_OUTLINED);
        }
        y += h + (last ? 16 : 2);
    }
    if (!found)
        add_label(list, "No settings found", x + 20, y + 12,
                  LABEL_STYLE_LABEL_SMALL, g.body_font, COLOR_MUTED);
    aroma_container_set_content_size(list, dp(w + 12), dp(y + 64));
    aroma_ui_request_redraw(NULL);
}

static bool on_settings_search(AromaNode *node, const char *text, void *user_data)
{
    (void)node;
    (void)user_data;
    fill_settings(text ? text : "");
    aroma_container_set_scroll(s_settings_list, 0, 0);
    return true;
}

 void build_settings_page(void)
{
    g.captured_page = CHAT_PAGE_SETTINGS;
    add_page_heading("Settings", "", CHAT_PAGE_SETTINGS);
    const int page_x = g.rail_width;
    int width = g.screen_width - page_x;
    AromaNode *search = aroma_search_bar_create(g.root, page_x + 16, 64,
                                                width - 32, 44,
                                                "Search settings");
    if (search) {
        capture_root_node(g.root, search);
        aroma_search_bar_set_font(search, g.small_font);
        aroma_search_bar_set_leading_icon(search, AROMA_ICON_SEARCH, g.icon_font);
        aroma_search_bar_set_on_change(search, on_settings_search, NULL);
        aroma_search_bar_setup_events(search, aroma_ui_request_redraw, NULL);
    }
    int list_height = g.screen_height - g.nav_bar_height - 120;
    if (list_height < 100)
        list_height = 100;
    s_settings_list = aroma_container_create(
        g.root, page_x + 12, 120, width - 24, list_height);
    if (!s_settings_list) {
        fprintf(stderr, "Failed to create the settings list\n");
        return;
    }
    capture_root_node(g.root, s_settings_list);
    make_scrollable(s_settings_list);
    aroma_container_set_scroll_direction(s_settings_list, AROMA_SCROLL_VERTICAL);
    aroma_container_set_clip_children(s_settings_list, true);
    s_settings_width = width - 36;
    if (s_settings_width > 640)
        s_settings_width = 640;
    if (s_settings_width < 200)
        s_settings_width = 200;
    fill_settings("");
    set_page_nodes_hidden(CHAT_PAGE_SETTINGS, true);
}


#if !defined(__ANDROID__) && !defined(__EMSCRIPTEN__) && !defined(_WIN32)
typedef struct {
    char *title;
    char *text;
} NotifyJob;

static void *notify_worker(void *arg)
{
    NotifyJob *job = (NotifyJob *)arg;
    pid_t pid = fork();
    if (pid == 0) {
        if (fork() == 0)
            execlp("notify-send", "notify-send", "-a", "Ember", "--",
                   job->title ? job->title : "Ember",
                   job->text ? job->text : "", (char *)NULL);
        _exit(0);
    }
    if (pid > 0)
        waitpid(pid, NULL, 0);
    free(job->title);
    free(job->text);
    free(job);
    return NULL;
}
#endif

 void notify_desktop(const char *title, const char *text)
{
#if defined(__ANDROID__) || defined(__EMSCRIPTEN__) || defined(_WIN32)
    (void)title;
    (void)text;
#else
    NotifyJob *job = malloc(sizeof(*job));
    if (!job)
        return;
    job->title = strdup(title ? title : "Ember");
    job->text = strdup(text ? text : "");
    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &attr, notify_worker, job) != 0) {
        free(job->title);
        free(job->text);
        free(job);
    }
    pthread_attr_destroy(&attr);
#endif
}


 bool on_app_back(void *user_data)
{
    (void)user_data;
    if (s_locked) {
        if (passcode_handle_back())
            return true;
        return false;
    }
    if (s_splash_on)
        return true;
    if (viewer_is_open()) {
        viewer_close();
        return true;
    }
    if (games_is_open()) {
        games_close();
        return true;
    }
    if (aroma_calendar_any_popup_open() ||
        aroma_datepicker_any_popup_open() ||
        aroma_timepicker_any_popup_open()) {
        aroma_calendar_close_popups();
        aroma_datepicker_close_popups();
        aroma_timepicker_close_popups();
        aroma_ui_request_redraw(NULL);
        return true;
    }
    if (close_sheets())
        return true;
    if (s_mention_buttons[0] &&
        !aroma_node_is_hidden(s_mention_buttons[0])) {
        hide_mention_nodes(true);
        aroma_ui_request_redraw(NULL);
        return true;
    }
    if (g.auth_page && !aroma_node_is_hidden(g.auth_page)) {
        if (s_setup_step_index > 0) {
            set_setup_step(s_setup_step_index - 1);
            return true;
        }
        if (g.backend.ready || g.test_mode) {
            hide_auth_page();
            if (g.mobile_layout)
                show_page(CHAT_PAGE_CHATS);
            aroma_ui_request_redraw(NULL);
            return true;
        }
        return false;
    }
    if (g.current_page == CHAT_PAGE_CHATS)
        return false;
    if (g.mobile_layout) {
        on_back_to_chats(NULL, NULL);
        return true;
    }
    if (g.current_page == CHAT_PAGE_ROOMS ||
        g.current_page == CHAT_PAGE_DIRECT_MESSAGES)
        return false;
    return_to_conversation();
    return true;
}

 bool on_lock_app(AromaNode *node, void *user_data)
{
    char path[700];
    pin_path(path, sizeof(path));
    if (access(path, F_OK) != 0)
        return on_set_passcode(node, user_data);
    if (voice_note_recording()) {
        voice_note_cancel();
        set_button_icon(g.mic_button, AROMA_ICON_MIC, "Record voice message");
    }
    stop_player();
    hide_mention_nodes(true);
    close_sheets();
    lock_show();
    return true;
}
