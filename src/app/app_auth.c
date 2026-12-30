#include "app_state.h"

 AromaNode *add_auth_text(AromaNode *parent, const char *text, int x,
                                int y, AromaLabelStyle style, AromaFont *font,
                                uint32_t color)
{
    AromaNode *label = aroma_label_create(parent, text, x, y, style);
    if (label)
        set_font(label, font, color);
    return label;
}

 void set_auth_status(const char *text, bool error)
{
    if (!g.auth_status)
        return;
    char display[320];
    snprintf(display, sizeof(display), "%s", text ? text : "");
    if (g.auth_form_width > 64 && display[0]) {
        int max_width = g.auth_form_width - 8;
        size_t len = strlen(display);
        if (font_width_dp(g.small_font, display, 1.0f) > max_width) {
            while (len > 3 &&
                   font_width_dp(g.small_font, display, 1.0f) + 12 > max_width)
                display[--len] = '\0';
            if (len >= 3) {
                display[len - 3] = '.';
                display[len - 2] = '.';
                display[len - 1] = '.';
                display[len] = '\0';
            }
        }
    }
    aroma_label_set_text(g.auth_status, display);
    aroma_label_set_color(g.auth_status, error ? COLOR_ERROR : COLOR_MUTED);
    center_label_x(g.auth_status, g.auth_center_x, g.small_font);
}

 bool on_auth_field_submit(AromaNode *node, const char *text,
                                 void *user_data)
{
    (void)text;
    (void)user_data;
    return on_account_submit(node, NULL);
}

 void hide_auth_page(void)
{
    if (g.auth_page)
        aroma_node_set_hidden(g.auth_page, true);
}

 void enter_test_mode(void)
{
    g.test_mode = true;
    g.backend.ready = false;
    g.current_user_id = 1;
    snprintf(g.account_display_name, sizeof(g.account_display_name), "%s",
             "Test mode");
    hide_auth_page();
    if (g.sidebar_account_name)
        aroma_label_set_text(g.sidebar_account_name, "Test mode");
    update_header();
    update_composer_placeholder();
    rebuild_channels();
    rebuild_messages();
    rebuild_members_panel();
    populate_activity_list();
    populate_voice_page();
    show_page(CHAT_PAGE_ROOMS);
    set_status("Test mode · backend unavailable");
    aroma_ui_request_redraw(NULL);
}

 void update_auth_back_button(void)
{
    if (!g.auth_back_button)
        return;
    if (g.backend.ready || g.test_mode) {
        aroma_button_set_label(g.auth_back_button, "Back to chat");
        aroma_node_set_hidden(g.auth_back_button, false);
    } else if (!g.backend_available) {
        aroma_button_set_label(g.auth_back_button, "Continue in test mode");
        aroma_node_set_hidden(g.auth_back_button, false);
    } else {
        aroma_node_set_hidden(g.auth_back_button, true);
    }
}


AromaNode *s_setup_nodes[3][32];
int s_setup_count[3];
int s_setup_step_index;
AromaNode *s_setup_initial;

 AromaNode *setup_node(int step, AromaNode *node)
{
    if (node && s_setup_count[step] < 32)
        s_setup_nodes[step][s_setup_count[step]++] = node;
    return node;
}

 void set_setup_step(int step)
{
    if (step < 0)
        step = 0;
    if (step > 2)
        step = 2;
    s_setup_step_index = step;
    for (int s = 0; s < 3; ++s)
        for (int i = 0; i < s_setup_count[s]; ++i)
            aroma_node_set_hidden(s_setup_nodes[s][i], s != step);
    aroma_ui_set_focused_node(NULL);
    aroma_ui_request_redraw(NULL);
}

 bool on_setup_step(AromaNode *node, void *user_data)
{
    (void)node;
    set_setup_step((int)(intptr_t)user_data);
    return true;
}


 bool on_setup_name_changed(AromaNode *node, const char *text,
                                  void *user_data)
{
    (void)node;
    (void)user_data;
    char initial[5] = "?";
    if (text && !text_is_blank(text)) {
        text += strspn(text, " \t");
        size_t n = 1;
        while (n < 4 && ((unsigned char)text[n] & 0xC0) == 0x80)
            ++n;
        memcpy(initial, text, n);
        initial[n] = '\0';
    }
    if (s_setup_initial) {
        aroma_label_set_text(s_setup_initial, initial);
        center_label_x(s_setup_initial, g.auth_center_x, g.title_font);
    }
    return true;
}

 void show_auth_page(void)
{
    close_sheets();
    update_auth_back_button();
    if (g.auth_page)
        aroma_node_set_hidden(g.auth_page, false);
    on_setup_name_changed(NULL, "", NULL);
    if (g.terms_checkbox)
        aroma_checkbox_set_checked(g.terms_checkbox, false);
    legal_reset_terms_read();
    set_setup_step(0);
}

 bool on_account_submit(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (!g.account_name || !g.account_username)
        return true;
    const char *name = aroma_textbox_get_text(g.account_name);
    if (text_is_blank(name)) {
        aroma_textbox_set_error(g.account_name, true,
                                "Enter the name people will see.");
        return true;
    }
    aroma_textbox_set_error(g.account_name, false, NULL);
    if (!g.backend_available) {
        set_auth_status("Local storage is unavailable.", true);
        return true;
    }
    /* Terms must be read and accepted before an account exists. */
    if (!legal_terms_read()) {
        set_auth_status("Read the Terms to the end first.", true);
        open_community_guidelines_sheet();
        return true;
    }
    if (!aroma_checkbox_is_checked(g.terms_checkbox)) {
        set_auth_status("Accept the Terms to continue.", true);
        return true;
    }
    set_auth_status("Setting up…", false);
    cJSON *body = cJSON_CreateObject();
    if (!body) {
        set_auth_status("Could not start setup.", true);
        return true;
    }
    cJSON_AddStringToObject(body, "name", name);
    cJSON_AddStringToObject(body, "username",
                            aroma_textbox_get_text(g.account_username));
    if (g.account_about)
        cJSON_AddStringToObject(body, "about",
                                aroma_textbox_get_text(g.account_about));
    char accent[8];
    snprintf(accent, sizeof(accent), "#%06X",
             (unsigned)(COLOR_PRIMARY & 0xFFFFFFu));
    cJSON_AddStringToObject(body, "accentColor", accent);
    cJSON *response =
        p2p_request(&g.backend, "POST", "/api/auth/register", body);
    cJSON_Delete(body);
    if (!response) {
        set_auth_status(p2p_error(&g.backend), true);
        return true;
    }

    const cJSON *token =
        cJSON_GetObjectItemCaseSensitive(response, "token");
    const cJSON *user =
        cJSON_GetObjectItemCaseSensitive(response, "user");
    char new_token[sizeof(g.backend.token)];
    char display_name[sizeof(g.account_display_name)];
    bool valid = cJSON_IsString(token) && token->valuestring &&
                 strlen(token->valuestring) < sizeof(new_token) &&
                 copy_json_text(display_name, sizeof(display_name), user,
                                "displayName");
    if (!valid) {
        cJSON_Delete(response);
        set_auth_status("Setup returned an invalid profile.", true);
        return true;
    }
    snprintf(new_token, sizeof(new_token), "%s", token->valuestring);
    cJSON_Delete(response);

    P2PClient previous_backend = g.backend;
    char previous_display_name[sizeof(g.account_display_name)];
    snprintf(g.backend.token, sizeof(g.backend.token), "%s", new_token);
    snprintf(g.account_display_name, sizeof(g.account_display_name), "%s",
             display_name);
    if (!backend_load_workspace()) {
        char load_error[sizeof(g.backend.error)];
        snprintf(load_error, sizeof(load_error), "%s",
                 p2p_error(&g.backend));
        g.backend = previous_backend;
        snprintf(g.account_display_name, sizeof(g.account_display_name), "%s",
                 previous_display_name);
        backend_load_workspace();
        set_status(load_error);
        set_auth_status(load_error[0]
                            ? load_error
                            : "Set up, but your data could not load.",
                        true);
        return true;
    }

    g.backend.ready = true;
    if (g.in_voice)
        (void)backend_leave_voice();
    if (!g.rtc) {
        g.rtc = aroma_webrtc_create(g.backend.base_url, g.backend.token,
                                    g.current_user_id);
        if (g.rtc && !g.media_io)
            g.media_io = media_io_create(g.rtc);
    } else {
        aroma_webrtc_set_auth(g.rtc, g.backend.base_url, g.backend.token,
                              g.current_user_id);
    }
    if (g.composer)
        aroma_textbox_set_text(g.composer, "");
    if (g.send_button)
        aroma_button_set_disabled(g.send_button, true);
    if (g.search)
        aroma_search_bar_set_text(g.search, "");
    clear_reply_target();
    update_header();
    update_composer_placeholder();
    if (g.section_label)
        aroma_label_set_text(g.section_label,
                             g.direct_mode ? "DIRECT MESSAGES" : "ROOMS");
    rebuild_channels();
    rebuild_messages();
    rebuild_members_panel();
    populate_activity_list();
    populate_voice_page();
    if (g.sidebar_account_name)
        aroma_label_set_text(g.sidebar_account_name,
                             g.account_display_name);
    aroma_dialog_hide(g.account_dialog);
    hide_auth_page();
    show_page(g.channel_count > 0 ? (g.mobile_layout ? CHAT_PAGE_CHATS : CHAT_PAGE_ROOMS) : (g.mobile_layout ? CHAT_PAGE_CHATS : CHAT_PAGE_ROOMS));
    set_status("All set");
    return true;
}