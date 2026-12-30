#include "app_state.h"
#include <strings.h>

#ifndef AROMA_ICON_CIRCLE
#define AROMA_ICON_CIRCLE "\xee\x81\xa1"
#endif
#ifndef AROMA_ICON_CIRCLE_OUTLINE
#define AROMA_ICON_CIRCLE_OUTLINE "\xee\xa0\xb6"
#endif
#ifndef AROMA_ICON_DO_NOT_DISTURB
#define AROMA_ICON_DO_NOT_DISTURB "\xee\x99\x84"
#endif
#ifndef AROMA_ICON_SCHEDULE
#define AROMA_ICON_SCHEDULE "\xee\xa2\xb5"
#endif
#ifndef AROMA_ICON_CHECK_CIRCLE
#define AROMA_ICON_CHECK_CIRCLE "\xee\xa1\xac"
#endif
#ifndef AROMA_ICON_DELETE
#define AROMA_ICON_DELETE "\xee\xa1\xb2"
#endif
#ifndef AROMA_ICON_VERIFIED_USER
#define AROMA_ICON_VERIFIED_USER "\xee\xa3\xa8"
#endif
#ifndef AROMA_ICON_VPN_KEY
#define AROMA_ICON_VPN_KEY "\xee\x83\x9a"
#endif

 void hide_invite_qr(void)
{
    if (g.invite_qr_canvas) {
        aroma_node_set_hidden(g.invite_qr_canvas, false);
    }
    if (g.invite_qr_url) {
        aroma_label_set_text(g.invite_qr_url, "");
        aroma_node_set_hidden(g.invite_qr_url, false);
    }
    if (g.invite_qr_url2) {
        aroma_label_set_text(g.invite_qr_url2, "");
        aroma_node_set_hidden(g.invite_qr_url2, false);
    }
    if (g.invite_qr_hint) {
        aroma_label_set_text(g.invite_qr_hint, "");
        aroma_node_set_hidden(g.invite_qr_hint, false);
    }
}


 void show_qr_bitmap(AromaNode *view, const QrCode *qr)
{
    enum { SCALE = 8, QUIET = 4, MAX = (QR_CODE_MAX_SIZE + 2 * QUIET) * SCALE };
    static uint8_t rgba[MAX * MAX * 4];
    int side = (qr->size + 2 * QUIET) * SCALE;
    for (int y = 0; y < side; ++y) {
        for (int x = 0; x < side; ++x) {
            int mx = x / SCALE - QUIET, my = y / SCALE - QUIET;
            bool dark = mx >= 0 && my >= 0 && mx < qr->size && my < qr->size &&
                        qr->modules[my * qr->size + mx];
            uint8_t *p = &rgba[(y * side + x) * 4];
            p[0] = p[1] = p[2] = dark ? 0 : 255;
            p[3] = 255;
        }
    }
    draw_qr_logo(rgba, side, qr->size * SCALE, SCALE);
    aroma_video_push_frame(view, rgba, side, side);
}

static void set_invite_url_label(void)
{
    if (!g.invite_qr_url)
        return;
    size_t url_len = strlen(g.invite_url);
    char line1[48];
    char line2[48];
    snprintf(line1, sizeof(line1), "%.30s", g.invite_url);
    if (url_len > 30) {
        size_t rest = url_len - 30;
        snprintf(line2, sizeof(line2), "%.30s%s", g.invite_url + 30,
                 rest > 30 ? "…" : "");
    } else {
        line2[0] = '\0';
    }
    aroma_label_set_text(g.invite_qr_url, line1);
    if (g.invite_qr_url2) {
        aroma_label_set_text(g.invite_qr_url2, line2);
        aroma_node_set_hidden(g.invite_qr_url2, line2[0] == '\0');
    }
}

static void render_invite_qr(void)
{
    if (!g.invite_qr_canvas || !g.invite_qr_url || !g.invite_qr_hint)
        return;
    if (!g.invite_url[0]) {
        hide_invite_qr();
        return;
    }
    set_invite_url_label();
    aroma_node_set_hidden(g.invite_qr_canvas, false);
    aroma_node_set_hidden(g.invite_qr_url, false);
    aroma_node_set_hidden(g.invite_qr_hint, false);
    QrCode qr;
    if (!qr_code_encode_limited(g.invite_url, 10, &qr)) {
        aroma_node_set_hidden(g.invite_qr_canvas, true);
        aroma_label_set_text(g.invite_qr_hint,
                             "QR unavailable · share the link instead");
        aroma_ui_request_redraw(NULL);
        return;
    }
    show_qr_bitmap(g.invite_qr_canvas, &qr);
    if (g.invite_expires[0]) {
        char hint[80];
        snprintf(hint, sizeof(hint), "Scan to join · %s",
                 g.invite_expires);
        aroma_label_set_text(g.invite_qr_hint, hint);
    } else {
        aroma_label_set_text(g.invite_qr_hint, "Scan to join this community");
    }
    aroma_node_set_hidden(g.invite_qr_hint, false);
    aroma_ui_request_redraw(NULL);
}

 void on_sheet_done(void *user_data)
{
    (void)user_data;
    aroma_bottom_sheet_hide(g.invite_sheet);
}

static bool create_invite_link_for_active_channel(void)
{
    if (!g.invite_sheet || g.active_channel < 0 ||
        g.active_channel >= g.channel_count)
        return false;
    ChatChannel *channel = &g.channels[g.active_channel];
    if (!g.backend.ready)
        return false;
    char path[96];
    snprintf(path, sizeof(path), "/api/channels/%d/invites", channel->id);
    cJSON *body = cJSON_CreateObject();
    if (!body)
        return false;
    cJSON *result = p2p_request(&g.backend, "POST", path, body);
    cJSON_Delete(body);
    if (!result)
        return false;
    char url[320];
    if (!copy_json_text(url, sizeof(url), result, "url"))
        url[0] = '\0';
    char expires_iso[32];
    if (!copy_json_text(expires_iso, sizeof(expires_iso), result, "expiresAt"))
        expires_iso[0] = '\0';
    cJSON_Delete(result);
    if (!url[0])
        return false;
    snprintf(g.invite_url, sizeof(g.invite_url), "%s", url);
    g.invite_expires[0] = '\0';
    int exp_year = 0, exp_month = 0, exp_day = 0;
    if (expires_iso[0] &&
        sscanf(expires_iso, "%d-%d-%d", &exp_year, &exp_month, &exp_day) == 3 &&
        exp_month >= 1 && exp_month <= 12) {
        static const char *const months[] = {
            "Jan", "Feb", "Mar", "Apr", "May", "Jun",
            "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
        };
        snprintf(g.invite_expires, sizeof(g.invite_expires),
                 "expires %s %d", months[exp_month - 1], exp_day);
    }
    g.invite_url_channel = g.active_channel;
    return true;
}

 bool on_invite_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (!g.invite_sheet || g.active_channel < 0 ||
        g.active_channel >= g.channel_count)
        return true;
    if (g.channels[g.active_channel].direct) {
        set_status("Invitations are available from rooms.");
        return true;
    }
    if (g.invite_url_channel != g.active_channel) {
        g.invite_url[0] = '\0';
        g.invite_expires[0] = '\0';
        g.invite_url_channel = -1;
    }
    if (!g.invite_url[0])
        (void)create_invite_link_for_active_channel();

    aroma_bottom_sheet_set_title(g.invite_sheet, "Invite people");
    aroma_bottom_sheet_set_message(
        g.invite_sheet,
        g.invite_url[0]
            ? "Scan this QR code, or copy the invite."
            : p2p_error(&g.backend));
    render_invite_qr();
    open_sheet(g.invite_sheet);
    return true;
}


 bool on_copy_invite(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    bool ok = g.invite_url[0] && copy_to_clipboard(g.invite_url);
    if (g.invite_qr_hint) {
        aroma_label_set_text(g.invite_qr_hint,
                             ok ? "Invite copied"
                             : !g.invite_url[0] ? "No invite to copy yet"
                                                : "Could not copy the invite");
        aroma_ui_request_redraw(NULL);
    }
    return true;
}


 bool on_say_hi(AromaNode *node, void *user_data)
{
    if (g.composer) {
        aroma_textbox_set_text(g.composer, "Hi!");
        return on_send_clicked(node, user_data);
    }
    return true;
}

 bool on_join_call(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    ringtone_stop();
    close_sheets();
    int index = find_channel_by_id(s_call_channel);
    if (index < 0 && backend_load_channels())
        index = find_channel_by_id(s_call_channel);
    if (index < 0) {
        set_status("That call is no longer available.");
        return true;
    }
    if (g.in_voice && g.voice_channel_id != s_call_channel)
        (void)backend_leave_voice();
    open_activity_channel(index);
    if (!g.channels[index].voice)
        (void)on_call_clicked(NULL, NULL);
    return true;
}


 bool on_unfriend_chat(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    static int armed_user;
    static time_t armed_until;
    ChatChannel *channel =
        g.active_channel >= 0 && g.active_channel < g.channel_count
            ? &g.channels[g.active_channel]
            : NULL;
    if (!channel || !channel->direct || channel->peer_user_id < 1) {
        ringtone_stop();
    close_sheets();
        set_status("Open a direct chat to unfriend someone.");
        return true;
    }
    if (armed_user != channel->peer_user_id || time(NULL) > armed_until) {
        armed_user = channel->peer_user_id;
        armed_until = time(NULL) + 8;
        set_status("Tap Unfriend again to confirm.");
        if (node)
            aroma_button_set_label(node, "Tap again to confirm");
        else if (g.mobile_layout)
            open_sheet(g.actions_sheet);
        return true;
    }
    armed_user = 0;
    if (node)
        aroma_button_set_label(node, "Unfriend");
    ringtone_stop();
    close_sheets();
    FriendActionContext context = {0};
    context.user_id = channel->peer_user_id;
    (void)on_friend_remove(NULL, &context);
    if (backend_load_channels()) {
        rebuild_channels();
        rebuild_messages();
        update_header();
        update_composer_placeholder();
        if (g.mobile_layout)
            show_page(CHAT_PAGE_CHATS);
    }
    return true;
}

 void on_unfriend_action(void *user_data)
{
    (void)user_data;
    (void)on_unfriend_chat(NULL, NULL);
}

 bool refresh_friends(void)
{
    if (g.backend.ready &&
        (!backend_load_friends() || !backend_load_blocked())) {
        show_backend_error("Friends refresh failed");
        return false;
    }
    rebuild_friends_list();
    rebuild_channels();
    rebuild_blocked_users_list();
    return true;
}

AromaNode *s_blocked_sheet = NULL;
AromaNode *s_report_sheet = NULL;
static AromaNode *s_blocked_list;
static AromaNode *s_report_input = NULL;
static char s_report_context[512] = "General help or safety report";

static bool on_blocked_unblock_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    int user_id = (int)(intptr_t)user_data;
    if (friend_unblock_user(user_id)) {
        set_status("User unblocked.");
        rebuild_blocked_users_list();
    }
    return true;
}

void rebuild_blocked_users_list(void)
{
    if (!s_blocked_list)
        return;
    aroma_node_remove_all_children(s_blocked_list);
    int width = sheet_content_width();
    int list_width = width < 200 ? 200 : width;
    if (g.blocked_count == 0) {
        add_label(s_blocked_list,
                  "No blocked users. You can block someone from any message.",
                  4, 8, LABEL_STYLE_LABEL_SMALL, g.body_font, COLOR_MUTED);
        aroma_container_set_content_size(s_blocked_list, dp(list_width), dp(72));
        aroma_container_set_scroll(s_blocked_list, 0, 0);
        return;
    }
    AromaNode *chunk = NULL;
    int y = 0;
    for (int i = 0; i < g.blocked_count; ++i) {
        AromaNode *box = list_box(s_blocked_list, &chunk, list_width, 12);
        BlockedEntry *entry = &g.blocked[i];
        add_card(box, 0, y, list_width, 68, COLOR_SURFACE, 12.0f);
        add_avatar(box, entry->name, 10, y + 14, 40,
                   entry->user_id);
        char name[64];
        snprintf(name, sizeof(name), "%.26s", entry->name);
        add_label(box, name, 60, y + 12,
                  LABEL_STYLE_LABEL_MEDIUM, g.body_font, COLOR_TEXT);
        char subtitle[96];
        if (entry->username[0])
            snprintf(subtitle, sizeof(subtitle), "@%.30s", entry->username);
        else
            snprintf(subtitle, sizeof(subtitle), "User ID %d",
                     entry->user_id);
        add_label(box, subtitle, 60, y + 37,
                  LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
        int button_w = 88;
        if (60 + button_w + 8 > list_width)
            button_w = 72;
        add_button(box, "Unblock", list_width - button_w - 8,
                   y + 12, button_w, 44,
                   on_blocked_unblock_clicked,
                   (void *)(intptr_t)entry->user_id, BUTTON_TYPE_TONAL);
        y += 76;
    }
    aroma_container_set_content_size(s_blocked_list, dp(list_width), dp(y + 4));
    aroma_container_set_scroll(s_blocked_list, 0, 0);
}

void open_blocked_users_sheet(void)
{
    if (!g.backend.ready) {
        set_status("Finish setting up before managing blocked users.");
        return;
    }
    if (!backend_load_blocked()) {
        show_backend_error("Could not load blocked users");
        return;
    }
    if (!s_blocked_sheet) {
        s_blocked_sheet = make_sheet(
            "Blocked users",
            "Blocked people cannot message, call, or send you friend requests.",
            360, "Close");
        if (!s_blocked_sheet)
            return;
        AromaNode *area =
            aroma_bottom_sheet_get_content_area(s_blocked_sheet);
        if (!area)
            return;
        int w = sheet_content_width();
        s_blocked_list = aroma_container_create(area, 0, 0, w, 360);
        if (!s_blocked_list)
            return;
        make_scrollable(s_blocked_list);
    }
    rebuild_blocked_users_list();
    open_sheet(s_blocked_sheet);
}

bool friend_block_user(int user_id, const char *name, const char *username,
                       const char *peer_id)
{
    if (!g.backend.ready) {
        set_status("Finish setting up before blocking users.");
        return false;
    }
    if (user_id < 1 || user_id == g.current_user_id) {
        set_status("You cannot block this user.");
        return false;
    }
    bool active_was_blocked_dm = false;
    if (g.active_channel >= 0 && g.active_channel < g.channel_count) {
        ChatChannel *channel = &g.channels[g.active_channel];
        active_was_blocked_dm = channel->direct &&
                                channel->peer_user_id == user_id;
    }
    int active_id = g.active_channel >= 0 && g.active_channel < g.channel_count
                        ? g.channels[g.active_channel].id
                        : 0;
    cJSON *body = cJSON_CreateObject();
    if (!body) {
        set_status("Could not prepare the block request.");
        return false;
    }
    cJSON_AddNumberToObject(body, "userId", user_id);
    if (name && name[0])
        cJSON_AddStringToObject(body, "displayName", name);
    if (username && username[0])
        cJSON_AddStringToObject(body, "username", username);
    if (peer_id && peer_id[0])
        cJSON_AddStringToObject(body, "peerId", peer_id);
    cJSON *result = p2p_request(&g.backend, "POST", "/api/blocks", body);
    cJSON_Delete(body);
    if (!result) {
        show_backend_error("Could not block user");
        return false;
    }
    cJSON_Delete(result);
    if (g.in_voice && g.voice_channel_id > 0 && active_was_blocked_dm)
        (void)backend_leave_voice();
    ringtone_stop();
    (void)refresh_friends();
    if (active_was_blocked_dm) {
        g.active_channel = -1;
        g.direct_mode = false;
        g.reply_target_id = 0;
        g.pending_attachment_count = 0;
        if (g.mobile_layout)
            show_page(CHAT_PAGE_CHATS);
        else
            show_page(CHAT_PAGE_ROOMS);
    } else if (active_id > 0) {
        int idx = find_channel_by_id(active_id);
        if (idx >= 0) {
            g.active_channel = idx;
            (void)backend_load_messages(idx, NULL);
        }
    }
    rebuild_channels();
    rebuild_messages();
    rebuild_members_panel();
    update_header();
    update_composer_placeholder();
    set_status("User blocked. Their messages and calls are now hidden.");
    aroma_ui_request_redraw(NULL);
    return true;
}

bool friend_unblock_user(int user_id)
{
    if (!g.backend.ready || user_id < 1)
        return false;
    char path[96];
    snprintf(path, sizeof(path), "/api/blocks/%d", user_id);
    cJSON *result = p2p_request(&g.backend, "DELETE", path, NULL);
    if (!result) {
        show_backend_error("Could not unblock user");
        return false;
    }
    cJSON_Delete(result);
    (void)refresh_friends();
    int active_id = g.active_channel >= 0 && g.active_channel < g.channel_count
                        ? g.channels[g.active_channel].id
                        : 0;
    if (active_id > 0) {
        int idx = find_channel_by_id(active_id);
        if (idx >= 0) {
            g.active_channel = idx;
            (void)backend_load_messages(idx, NULL);
        }
    }
    rebuild_channels();
    rebuild_messages();
    update_header();
    update_composer_placeholder();
    aroma_ui_request_redraw(NULL);
    return true;
}

static bool try_open_external(const char *url)
{
    if (!url || !url[0])
        return false;
#ifdef __ANDROID__
    return aroma_android_open_url(url);
#else
    aroma_ui_open_url(url);
    return true;
#endif
}

bool on_open_support(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    open_report_sheet(NULL, 0, 0, 0);
    return true;
}

static size_t url_encode_component(const char *input, char *output,
                                   size_t output_size)
{
    if (!output || output_size == 0)
        return 0;
    size_t used = 0;
    output[0] = '\0';
    if (!input)
        return 0;
    static const char hex[] = "0123456789ABCDEF";
    for (const unsigned char *p = (const unsigned char *)input;
         *p && used + 4 < output_size; ++p) {
        unsigned char c = *p;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' ||
            c == '~') {
            output[used++] = (char)c;
        } else {
            output[used++] = '%';
            output[used++] = hex[c >> 4];
            output[used++] = hex[c & 0x0f];
        }
    }
    output[used] = '\0';
    return used;
}

static void build_report_text(char *out, size_t out_size)
{
    const char *details =
        s_report_input ? aroma_textbox_get_text(s_report_input) : "";
    if (!details)
        details = "";
    while (*details == ' ' || *details == '\t')
        details++;
    snprintf(out, out_size,
             "Ember safety/help report\n\n%s\n\nDetails: %s\n\n"
             "App: Ember 0.0.1 (1)\n",
             s_report_context, details[0] ? details : "(not provided)");
}

static bool on_report_send_email(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    char report[1024];
    char encoded[3072];
    char url[4096];
    build_report_text(report, sizeof(report));
    url_encode_component(report, encoded, sizeof(encoded));
    snprintf(url, sizeof(url),
             "mailto:overflowtn@gmail.com?subject=Ember%%20safety%%20report"
             "&body=%s",
             encoded);
    if (try_open_external(url)) {
        aroma_bottom_sheet_hide(s_report_sheet);
        set_status("Choose an email app to send the report.");
    } else {
        copy_to_clipboard(report);
        set_status("No email app found. Report copied to clipboard.");
    }
    return true;
}

static bool on_report_open_github(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    char report[1024];
    char encoded[3072];
    char url[4096];
    build_report_text(report, sizeof(report));
    url_encode_component(report, encoded, sizeof(encoded));
    snprintf(url, sizeof(url),
             "https://github.com/BinaryInkTN/Ember/issues/new"
             "?labels=report&title=Ember%%20safety%%20report&body=%s",
             encoded);
    if (try_open_external(url)) {
        aroma_bottom_sheet_hide(s_report_sheet);
        set_status("Opening GitHub report form in your browser.");
    } else {
        set_status("Could not open browser. Use email or copy instead.");
    }
    return true;
}

static bool on_report_copy(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    char report[1024];
    build_report_text(report, sizeof(report));
    if (copy_to_clipboard(report)) {
        aroma_bottom_sheet_hide(s_report_sheet);
        set_status("Report details copied to clipboard.");
    } else {
        set_status("Could not copy report details.");
    }
    return true;
}

static bool on_report_child_safety(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (s_report_sheet)
        aroma_bottom_sheet_hide(s_report_sheet);
    open_child_safety_sheet();
    set_status("Child Safety Standards opened in Ember.");
    return true;
}

void open_report_sheet(const char *reported_name, int reported_user_id,
                       int channel_id, int message_id)
{
    if (!s_report_sheet) {
        s_report_sheet = make_sheet(
            "Help & safety",
            "Describe a safety concern, bug, or question and choose how to send it to the maintainers.",
            380, "Close");
        if (!s_report_sheet)
            return;
        AromaNode *area =
            aroma_bottom_sheet_get_content_area(s_report_sheet);
        if (!area)
            return;
        int w = sheet_content_width();
        AromaNode *scroll = aroma_container_create(area, 0, 0, w, 360);
        if (!scroll)
            return;
        make_scrollable(scroll);
        aroma_container_set_scroll_direction(scroll, AROMA_SCROLL_VERTICAL);
        aroma_container_set_clip_children(scroll, true);
        aroma_container_set_content_size(scroll, dp(w), dp(396));
        s_report_input = aroma_textbox_create_ex(
            scroll, 0, 0, w, 52, "Describe the concern (optional)",
            AROMA_TEXTBOX_OUTLINED);
        if (!s_report_input)
            return;
        aroma_textbox_set_font(s_report_input, g.body_font);
        aroma_textbox_set_max_length(s_report_input, 400);
        (void)aroma_textbox_setup_events_ex(s_report_input,
                                            aroma_ui_request_redraw, NULL);
        add_button(scroll, "Send report by email", 0, 68, w, 48,
                   on_report_send_email, NULL, BUTTON_TYPE_FILLED);
        add_button(scroll, "Open GitHub report form", 0, 124, w, 48,
                   on_report_open_github, NULL, BUTTON_TYPE_TONAL);
        add_button(scroll, "Copy report details", 0, 180, w, 48,
                   on_report_copy, NULL, BUTTON_TYPE_OUTLINED);
        add_button(scroll, "Child Safety Standards", 0, 236, w, 48,
                   on_report_child_safety, NULL, BUTTON_TYPE_TEXT);
        add_label(scroll, "Private email: overflowtn@gmail.com", 0, 296,
                  LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
        add_label(scroll, "Child safety: overflowtn@gmail.com", 0, 320,
                  LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
        add_label(scroll, "GitHub reports are public.", 0, 344,
                  LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
        add_label(scroll, "Never include passwords or private keys.", 0, 368,
                  LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
    }
    bool has_target =
        reported_name && reported_name[0] && reported_user_id > 0;
    if (has_target) {
        snprintf(s_report_context, sizeof(s_report_context),
                 "Reported user: %.40s (ID %d)\nChannel ID: %d\n"
                 "Message ID: %d\nReason: objectionable content",
                 reported_name, reported_user_id, channel_id, message_id);
        char message[256];
        snprintf(message, sizeof(message),
                 "Report a message from %.32s. Describe the issue and choose how to send it to the maintainers.",
                 reported_name);
        aroma_bottom_sheet_set_title(s_report_sheet, "Report content");
        aroma_bottom_sheet_set_message(s_report_sheet, message);
    } else {
        snprintf(s_report_context, sizeof(s_report_context),
                 "General help or safety report");
        aroma_bottom_sheet_set_title(s_report_sheet, "Help & safety");
        aroma_bottom_sheet_set_message(
            s_report_sheet,
            "Describe a safety concern, bug, or question and choose how to send it to the maintainers.");
    }
    aroma_textbox_set_text(s_report_input, "");
    open_sheet(s_report_sheet);
}

static bool on_friend_accept(AromaNode *node, void *user_data)
{
    (void)node;
    FriendActionContext *context = user_data;
    if (!context || context->request_id < 1 || !g.backend.ready)
        return true;
    char path[128];
    snprintf(path, sizeof(path), "/api/friends/requests/%d/accept",
             context->request_id);
    cJSON *result =
        p2p_request(&g.backend, "POST", path, NULL);
    if (!result) {
        show_backend_error("Could not accept friend request");
        return true;
    }
    cJSON_Delete(result);
    refresh_friends();
    set_status("Friend request accepted");
    return true;
}

static bool on_friend_decline(AromaNode *node, void *user_data)
{
    (void)node;
    FriendActionContext *context = user_data;
    if (!context || context->request_id < 1 || !g.backend.ready)
        return true;
    char path[128];
    snprintf(path, sizeof(path), "/api/friends/requests/%d",
             context->request_id);
    cJSON *result =
        p2p_request(&g.backend, "DELETE", path, NULL);
    if (!result) {
        show_backend_error("Could not decline friend request");
        return true;
    }
    cJSON_Delete(result);
    refresh_friends();
    set_status("Friend request declined");
    return true;
}
 bool on_request_answer(AromaNode *node, void *user_data)
{
    (void)node;
    FriendActionContext context = {0};
    context.request_id = s_request_id;
    aroma_bottom_sheet_hide(s_request_sheet);
    return user_data ? on_friend_accept(NULL, &context)
                     : on_friend_decline(NULL, &context);
}

static bool on_friend_cancel(AromaNode *node, void *user_data)
{
    (void)node;
    FriendActionContext *context = user_data;
    if (!context || context->request_id < 1 || !g.backend.ready)
        return true;
    char path[128];
    snprintf(path, sizeof(path), "/api/friends/requests/%d",
             context->request_id);
    cJSON *result =
        p2p_request(&g.backend, "DELETE", path, NULL);
    if (!result) {
        show_backend_error("Could not cancel friend request");
        return true;
    }
    cJSON_Delete(result);
    refresh_friends();
    set_status("Friend request canceled");
    return true;
}

 bool on_friend_remove(AromaNode *node, void *user_data)
{
    (void)node;
    FriendActionContext *context = user_data;
    if (!context || context->user_id < 1 || !g.backend.ready)
        return true;
    char path[128];
    snprintf(path, sizeof(path), "/api/friends/%d", context->user_id);
    cJSON *result =
        p2p_request(&g.backend, "DELETE", path, NULL);
    if (!result) {
        show_backend_error("Could not remove friend");
        return true;
    }
    cJSON_Delete(result);
    refresh_friends();
    set_status("Friend removed");
    return true;
}

 bool on_friend_message(AromaNode *node, void *user_data)
{
    (void)node;
    FriendActionContext *context = user_data;
    if (!context || context->user_id < 1 || !g.backend.ready)
        return true;
    cJSON *body = cJSON_CreateObject();
    if (!body) {
        set_status("Could not prepare the direct message request.");
        return true;
    }
    cJSON_AddNumberToObject(body, "recipientId", context->user_id);
    cJSON *result =
        p2p_request(&g.backend, "POST", "/api/dms", body);
    cJSON_Delete(body);
    if (!result) {
        show_backend_error("Could not open direct message");
        return true;
    }
    int channel_id = json_number(result, "id");
    cJSON_Delete(result);
    if (!backend_load_channels()) {
        show_backend_error("Direct message opened, but refresh failed");
        return true;
    }
    int channel_index = find_channel_by_id(channel_id);
    if (channel_index < 0) {
        set_status("The direct message channel was not returned.");
        return true;
    }
    if (g.friends_sheet)
        aroma_bottom_sheet_hide(g.friends_sheet);
    open_activity_channel(channel_index);
    set_status("Direct message opened");
    return true;
}


#include "p2p.h"

static char s_verify_peer_id[64];
static char s_verify_peer_fp[24];
static bool s_verify_mode;

static void format_safety_number(const char *fp, char *out, size_t out_size)
{
    if (!out || out_size == 0)
        return;
    out[0] = '\0';
    if (!fp || strlen(fp) != 16)
        return;
    snprintf(out, out_size, "%.4s %.4s %.4s %.4s",
             fp, fp + 4, fp + 8, fp + 12);
}

static void show_friend_qr_payload(const char *payload);

static const char *friend_display_name(int user_id)
{
    for (int i = 0; i < g.friend_count; ++i) {
        if (g.friends[i].user_id == user_id && g.friends[i].name[0])
            return g.friends[i].name;
    }
    return "Friend";
}

static bool on_friend_verify_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    FriendActionContext *ctx = (FriendActionContext *)user_data;
    if (!ctx || ctx->user_id < 1)
        return true;
    const char *fname = friend_display_name(ctx->user_id);
    char peer_id[64] = "";
    char fp[24] = "";
    bool verified = false;
    if (!p2p_get_peer_id_by_user_id(ctx->user_id, peer_id, sizeof(peer_id)) ||
        !p2p_get_peer_fingerprint(peer_id, fp, sizeof(fp), &verified)) {
        char msg[96];
        snprintf(msg, sizeof(msg),
                 "Open a chat with %.24s first to verify their key.", fname);
        set_status(msg);
        return true;
    }
    snprintf(s_verify_peer_id, sizeof(s_verify_peer_id), "%s", peer_id);
    snprintf(s_verify_peer_fp, sizeof(s_verify_peer_fp), "%s", fp);
    s_verify_mode = true;

    char payload[128];
    snprintf(payload, sizeof(payload), "ember-fp:%s:%s", peer_id, fp);
    ringtone_stop();
    close_sheets();
    show_friend_qr_payload(payload);

    char safety[32];
    format_safety_number(fp, safety, sizeof(safety));
    snprintf(s_friend_code, sizeof(s_friend_code), "%s", safety);
    if (s_friend_qr_label) {
        char line1[96];
        snprintf(line1, sizeof(line1), "Safety #: %s", safety);
        aroma_label_set_text(s_friend_qr_label, line1);
        aroma_node_set_hidden(s_friend_qr_label, false);
    }
    if (s_friend_qr_label2) {
        char line2[96];
        snprintf(line2, sizeof(line2), "%.24s · %s", fname,
                 verified ? "Verified" : "Unverified");
        aroma_label_set_text(s_friend_qr_label2, line2);
        aroma_node_set_hidden(s_friend_qr_label2, false);
    }
    if (s_friend_qr_hint) {
        aroma_label_set_text(
            s_friend_qr_hint,
            verified ? "Matches your saved key. Tap below to copy."
                     : "Compare these digits with your friend, then tap below.");
        aroma_node_set_hidden(s_friend_qr_hint, false);
    }
    if (s_friend_qr_button)
        aroma_button_set_label(s_friend_qr_button,
                               verified ? "Copy safety number"
                                        : "Mark as Verified");
    if (s_friend_qr_sheet)
        open_sheet(s_friend_qr_sheet);
    set_status(verified ? "Friend identity is verified"
                        : "Compare safety number with your friend");
    return true;
}

 bool on_copy_friend_code(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (s_verify_mode && s_verify_peer_id[0] && s_verify_peer_fp[0]) {
        bool v_ok = p2p_verify_peer_fingerprint(s_verify_peer_id, s_verify_peer_fp);
        (void)(s_friend_code[0] && copy_to_clipboard(s_friend_code));
        s_verify_mode = false;
        s_verify_peer_id[0] = '\0';
        s_verify_peer_fp[0] = '\0';
        if (s_friend_qr_label2)
            aroma_label_set_text(s_friend_qr_label2,
                                 v_ok ? "Status: Verified identity"
                                      : "Status: Verification FAILED — key changed!");
        if (s_friend_qr_hint)
            aroma_label_set_text(s_friend_qr_hint,
                                 v_ok ? "Verified! Safety number copied."
                                      : "Warning: peer key no longer matches!");
        if (s_friend_qr_button)
            aroma_button_set_label(s_friend_qr_button,
                                   v_ok ? "Copy safety number"
                                        : "Key Changed");
        set_status(v_ok ? "Friend identity verified and saved"
                        : "SECURITY WARNING: peer key changed!");
        rebuild_friends_list();
        aroma_ui_request_redraw(NULL);
        return true;
    }
    bool ok = s_friend_code[0] && copy_to_clipboard(s_friend_code);
    if (s_friend_qr_hint) {
        aroma_label_set_text(s_friend_qr_hint,
                             ok ? "Copied. Send it to your friend."
#if defined(__EMSCRIPTEN__)
                                : "Could not copy the code.");
#else
                                : "Install wl-clipboard or xclip to copy.");
#endif
        aroma_ui_request_redraw(NULL);
    }
    return true;
}

 bool on_paste_friend_code(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (!g.friends_username)
        return true;
    char clip[1024];
    const char *start = clip;
    size_t length = 0;
    if (aroma_get_clipboard_text_ex(clip, sizeof(clip))) {
        while (*start && isspace((unsigned char)*start))
            ++start;
        length = strlen(start);
        while (length > 0 && isspace((unsigned char)start[length - 1]))
            --length;
    }
    const char *error = !length        ? "Clipboard is empty"
                        : length > 511 ? "Code is too long"
                                       : NULL;
    if (!error) {
        clip[(size_t)(start - clip) + length] = '\0';
        aroma_textbox_set_text(g.friends_username, start);
    }
    aroma_textbox_set_error(g.friends_username, error != NULL, error);
    aroma_ui_request_redraw(NULL);
    return true;
}

 bool on_friend_request_add(AromaNode *node, void *user_data);

static void friend_field_error(const char *error)
{
    aroma_textbox_set_error(g.friends_username, error != NULL, error);
    aroma_ui_request_redraw(NULL);
}

static void friend_field_code(bool found, const char *code)
{
    if (!found || strncmp(code, "aroma://", 8) != 0) {
        friend_field_error("No Ember QR found");
    } else if (strlen(code) > 511) {
        friend_field_error("Code is too long");
    } else {
        aroma_textbox_set_text(g.friends_username, code);
        friend_field_error(NULL);
    }
}


static struct {
    char path[1024], code[1024];
    bool busy, found, send, remove;
    atomic_bool done;
#ifndef __EMSCRIPTEN__
    pthread_t thread;
#endif
} s_scan;

static void *scan_worker(void *arg)
{
    (void)arg;
    s_scan.found = qr_scan_image_file(s_scan.path, s_scan.code,
                                      sizeof(s_scan.code));
    atomic_store(&s_scan.done, true);
    return NULL;
}


static void start_qr_scan(const char *path, bool send)
{
    if (s_scan.busy)
        return;
    snprintf(s_scan.path, sizeof(s_scan.path), "%s", path);
    s_scan.send = send;
    s_scan.remove = false;
    s_scan.busy = true;
    atomic_store(&s_scan.done, false);
    friend_field_error(NULL);
    set_status("Reading QR code...");
#ifndef __EMSCRIPTEN__
    if (pthread_create(&s_scan.thread, NULL, scan_worker, NULL) == 0)
        return;
    s_scan.thread = pthread_self();
#endif
    scan_worker(NULL);
}


 void qr_scan_join(void)
{
#ifndef __EMSCRIPTEN__
    if (s_scan.busy && !pthread_equal(s_scan.thread, pthread_self()))
        pthread_join(s_scan.thread, NULL);
#endif
}

void poll_qr_scan(void)
{
    if (!s_scan.busy || !atomic_load(&s_scan.done))
        return;
#ifndef __EMSCRIPTEN__
    if (!pthread_equal(s_scan.thread, pthread_self()))
        pthread_join(s_scan.thread, NULL);
#endif
    s_scan.busy = false;
    if (s_scan.remove)
        unlink(s_scan.path);
    set_status("");
    friend_field_code(s_scan.found, s_scan.code);
    if (s_scan.send && s_scan.found && !strncmp(s_scan.code, "aroma://", 8))
        on_friend_request_add(NULL, NULL);
}

#ifdef __ANDROID__

static atomic_int s_qr_photo_state;
static char s_qr_photo_path[1024];

 void on_qr_photo(const char *path)
{
    bool ok = path && path[0];
    if (ok)
        snprintf(s_qr_photo_path, sizeof(s_qr_photo_path), "%s", path);
    atomic_store_explicit(&s_qr_photo_state,
                          ok ? PICKER_READY : PICKER_CANCELLED,
                          memory_order_release);
}

 void poll_qr_photo(void)
{
    int state = atomic_load_explicit(&s_qr_photo_state, memory_order_acquire);
    if (state != PICKER_READY && state != PICKER_CANCELLED)
        return;
    atomic_store_explicit(&s_qr_photo_state, PICKER_IDLE,
                          memory_order_release);
    if (state == PICKER_CANCELLED) {
        if (g.friends_username)
            friend_field_error("No photo taken");
        return;
    }
    if (!g.friends_username || s_scan.busy) {
        unlink(s_qr_photo_path);
        return;
    }
    start_qr_scan(s_qr_photo_path, false);
    s_scan.remove = true;
}
#endif

 bool on_scan_friend_qr(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (!g.friends_username)
        return true;
#ifdef __ANDROID__
    aroma_android_capture_photo(on_qr_photo);
#else

    if (!aroma_file_dialog_available()) {
        friend_field_error("Paste the code instead");
        return true;
    }
    char *path = NULL;
    if (aroma_file_dialog_open("Choose a QR code image", NULL, NULL, &path) ==
        AROMA_FILE_DIALOG_OK) {
        start_qr_scan(path, false);
        aroma_file_dialog_free(path);
    }
#endif
    return true;
}

static void show_friend_qr_payload(const char *payload)
{
    if (!payload || !payload[0])
        return;
    snprintf(s_friend_code, sizeof(s_friend_code), "%s", payload);
    if (s_friend_qr_hint)
        aroma_label_set_text(s_friend_qr_hint,
                             "Show this QR or send your code.");
    if (!s_friend_qr_canvas)
        return;
    QrCode qr;
    if (!qr_code_encode_limited(payload, 10, &qr)) {
        if (s_friend_qr_label) {
            aroma_label_set_text(s_friend_qr_label, "QR unavailable for this code");
            aroma_node_set_hidden(s_friend_qr_label, false);
        }
        if (s_friend_qr_label2) {
            aroma_label_set_text(s_friend_qr_label2, "");
            aroma_node_set_hidden(s_friend_qr_label2, true);
        }
        if (s_friend_qr_hint) {
            aroma_label_set_text(s_friend_qr_hint,
                                 "Use the text code or safety number below.");
            aroma_node_set_hidden(s_friend_qr_hint, false);
        }
        set_status("Could not create a QR code for this friend profile.");
        return;
    }
    show_qr_bitmap(s_friend_qr_canvas, &qr);
    if (s_friend_qr_label) {
        char line1[96];
        snprintf(line1, sizeof(line1), "%.92s", payload);
        aroma_label_set_text(s_friend_qr_label, line1);
        aroma_node_set_hidden(s_friend_qr_label, false);
    }
    if (s_friend_qr_label2) {
        aroma_label_set_text(s_friend_qr_label2, "");
        aroma_node_set_hidden(s_friend_qr_label2, true);
    }
    if (s_friend_qr_hint) {
        aroma_label_set_text(s_friend_qr_hint,
                             "Scan this on another device to add me.");
        aroma_node_set_hidden(s_friend_qr_hint, false);
    }
}

 bool on_friend_my_qr_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (!g.backend.ready) {
        set_status("Finish setting up your profile first.");
        return true;
    }
    cJSON *result = p2p_request(&g.backend, "GET", "/api/friends/qr", NULL);
    if (!result) {
        show_backend_error("Could not create friend QR code");
        return true;
    }
    const cJSON *payload_item =
        cJSON_GetObjectItemCaseSensitive(result, "payload");
    const char *payload =
        cJSON_IsString(payload_item) && payload_item->valuestring
            ? payload_item->valuestring
            : "";
    if (!payload[0]) {
        cJSON_Delete(result);
        set_status("The local profile did not return a QR payload.");
        return true;
    }
    ringtone_stop();
    close_sheets();
    s_verify_mode = false;
    s_verify_peer_id[0] = '\0';
    s_verify_peer_fp[0] = '\0';
    if (s_friend_qr_button)
        aroma_button_set_label(s_friend_qr_button, "Copy friend code");
    show_friend_qr_payload(payload);
    cJSON_Delete(result);
    if (s_friend_qr_sheet)
        open_sheet(s_friend_qr_sheet);
    set_status("Show this QR code to a friend");
    return true;
}


 bool on_friend_request_add(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (!g.friends_username)
        return true;
    const char *raw = aroma_textbox_get_text(g.friends_username);
    if (text_is_blank(raw)) {
        aroma_textbox_set_error(g.friends_username, true,
                                "Paste a friend code or username.");
        return true;
    }
    if (!g.backend.ready) {
        aroma_textbox_set_error(g.friends_username, true,
                                "Finish setting up to use friends.");
        return true;
    }
    char username[1024];
    while (*raw && isspace((unsigned char)*raw))
        ++raw;
    size_t length = strlen(raw);
    while (length > 0 && isspace((unsigned char)raw[length - 1]))
        --length;
    if (length == 0 || length >= sizeof(username)) {
        aroma_textbox_set_error(g.friends_username, true,
                                "That is too long.");
        return true;
    }
    memcpy(username, raw, length);
    username[length] = '\0';
    bool code = strncmp(username, "aroma://", 8) == 0;
    bool address = !code && strstr(username, ".onion:") != NULL;
    if (!code && !address && access(username, R_OK) == 0) {
        start_qr_scan(username, true);
        return true;
    }
    cJSON *body = cJSON_CreateObject();
    if (!body) {
        set_status("Could not prepare the friend request.");
        return true;
    }
    cJSON_AddStringToObject(
        body, code ? "payload" : address ? "address" : "username", username);
    cJSON *result = p2p_request(&g.backend, "POST",
                                code      ? "/api/friends/qr"
                                : address ? "/api/peers/connect"
                                          : "/api/friends/requests",
                                body);
    cJSON_Delete(body);
    if (!result) {
        aroma_textbox_set_error(g.friends_username, true,
                                p2p_error(&g.backend));
        return true;
    }
    char request_state[24] = "";
    copy_json_text(request_state, sizeof(request_state), result, "status");
    cJSON_Delete(result);
    aroma_textbox_set_error(g.friends_username, false, NULL);
    aroma_textbox_set_text(g.friends_username, "");
    refresh_friends();
    set_status(strcmp(request_state, "joining_server") == 0
                   ? "Joining server"
               : address ? "Connecting to peer"
               : strcmp(request_state, "already_friends") == 0
                   ? "You are already friends"
               : strcmp(request_state, "accepted") == 0
                   ? "Friend added"
                   : "Friend request sent");
    return true;
}


 bool on_friend_username_submit(AromaNode *node, const char *text,
                                      void *user_data)
{
    (void)node;
    (void)text;
    (void)user_data;
    return on_friend_request_add(NULL, NULL);
}

static const char *presence_icon(const char *presence, uint32_t *color)
{
    *color = COLOR_MUTED;
    if (!strcasecmp(presence, "online") || !strcasecmp(presence, "available")) {
        *color = COLOR_GREEN;
        return AROMA_ICON_CIRCLE;
    }
    if (!strcasecmp(presence, "busy")) {
        *color = COLOR_WARN;
        return AROMA_ICON_DO_NOT_DISTURB;
    }
    if (!strcasecmp(presence, "away"))
        return AROMA_ICON_SCHEDULE;
    if (!strcasecmp(presence, "offline"))
        return AROMA_ICON_CIRCLE_OUTLINE;
    return NULL;
}

static int add_status_icon(const char *icon, int x, int y, uint32_t color)
{
    int offset = (font_line_height_dp(g.small_font) -
                  font_line_height_dp(g.icon_font)) / 2;
    add_label(g.friends_list, icon, x, y + offset,
              LABEL_STYLE_LABEL_SMALL, g.icon_font, color);
    return x + font_width_dp(g.icon_font, icon, 1.0f) + 4;
}

 void rebuild_friends_list(void)
{
    if (!g.friends_list)
        return;
    aroma_node_remove_all_children(g.friends_list);
    int width = g.dialog_form_width;
    if (width < 180)
        width = 180;
    AromaNode *chunk = NULL;
    int y = 6;
    if (!g.backend.ready) {
        add_label(g.friends_list,
                  "Finish setting up to use friends.",
                  8, y, LABEL_STYLE_LABEL_SMALL, g.body_font, COLOR_MUTED);
        aroma_container_set_content_size(g.friends_list, dp(width), dp(48));
        aroma_container_set_scroll(g.friends_list, 0, 0);
        return;
    }
    bool narrow = width < 300;
    int incoming_height = narrow ? 112 : 70;
    if (g.incoming_count > 0) {
        char heading[48];
        snprintf(heading, sizeof(heading), "Requests · %d", g.incoming_count);
        add_label(g.friends_list, heading, 4, y,
                  LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
        y += 26;
        for (int i = 0; i < g.incoming_count; ++i) {
            AromaNode *box = list_box(g.friends_list, &chunk, width, 12);
            FriendEntry *entry = &g.incoming[i];
            add_card(box, 0, y, width, incoming_height,
                     COLOR_SURFACE, 10.0f);
            char name[64];
            snprintf(name, sizeof(name), "%.24s", entry->name);
            add_label(box, name, 10, y + 8,
                      LABEL_STYLE_LABEL_SMALL, g.body_font, COLOR_TEXT);
            char subtitle[90];
            if (entry->username[0])
                snprintf(subtitle, sizeof(subtitle), "@%.30s · %.16s",
                         entry->username, entry->presence);
            else
                snprintf(subtitle, sizeof(subtitle), "%.40s", entry->presence);
            add_label(box, subtitle, 10, y + 29,
                      LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
            int accept_x;
            int decline_x;
            int button_y;
            if (narrow) {
                accept_x = 10;
                decline_x = 84;
                button_y = y + 66;
            } else {
                decline_x = width - 52;
                accept_x = decline_x - 52;
                button_y = y + 16;
            }
            g.friend_accept_contexts[i].request_id = entry->request_id;
            g.friend_accept_contexts[i].user_id = entry->user_id;
            g.friend_decline_contexts[i].request_id = entry->request_id;
            g.friend_decline_contexts[i].user_id = entry->user_id;
            add_icon_button(box, AROMA_ICON_CHECK, "Accept request",
                            accept_x, button_y, 48, on_friend_accept,
                            &g.friend_accept_contexts[i], BUTTON_TYPE_TONAL);
            add_icon_button(box, AROMA_ICON_CLOSE, "Decline request",
                            decline_x, button_y, 48, on_friend_decline,
                            &g.friend_decline_contexts[i],
                            BUTTON_TYPE_OUTLINED);
            y += incoming_height + 8;
        }
    }
    char heading[48];
    snprintf(heading, sizeof(heading), "Friends · %d", g.friend_count);
    add_label(g.friends_list, heading, 4, y,
              LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
    y += 26;
    if (g.friend_count == 0)
        add_label(g.friends_list,
                  "No friends yet. Paste a friend code above.",
                  8, y, LABEL_STYLE_LABEL_SMALL, g.body_font, COLOR_MUTED);
    for (int i = 0; i < g.friend_count; ++i) {
        AromaNode *box = list_box(g.friends_list, &chunk, width, 12);
        FriendEntry *entry = &g.friends[i];
        bool stacked = width < 480;
        int card_height = stacked ? 120 : 72;
        int button_y = stacked ? y + 64 : y + 12;
        add_card(box, 0, y, width, card_height, COLOR_SURFACE, 16.0f);
        char name[64];
        snprintf(name, sizeof(name), "%.24s", entry->name);
        int text_x = 16;
        if (width >= 320) {
            add_avatar(box, entry->name, 12, y + 16, 40,
                       entry->user_id);
            text_x = 64;
        }
        add_label(box, name, text_x, y + 14,
                  LABEL_STYLE_LABEL_SMALL, g.body_font, COLOR_TEXT);
        char subtitle[110];
        char peer_id[64] = "";
        char fp[24] = "";
        bool verified = false;
        bool has_fp = p2p_get_peer_id_by_user_id(entry->user_id, peer_id,
                                                sizeof(peer_id)) &&
                      p2p_get_peer_fingerprint(peer_id, fp, sizeof(fp), &verified);
        int status_x = text_x;
        uint32_t presence_color;
        const char *icon = presence_icon(entry->presence, &presence_color);
        if (icon)
            status_x = add_status_icon(icon, status_x, y + 36, presence_color);
        if (has_fp && verified)
            status_x = add_status_icon(AROMA_ICON_CHECK_CIRCLE, status_x,
                                       y + 36, COLOR_PRIMARY);
        subtitle[0] = '\0';
        if (entry->username[0])
            snprintf(subtitle, sizeof(subtitle), "@%.20s%s%.12s",
                     entry->username, icon ? "" : " · ",
                     icon ? "" : entry->presence);
        else if (!icon)
            snprintf(subtitle, sizeof(subtitle), "%.24s", entry->presence);
        if (subtitle[0])
            add_label(box, subtitle, status_x, y + 36,
                      LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
        int message_x = width - 56;
        int remove_x = message_x - 56;
        int verify_x = remove_x - 56;
        g.friend_message_contexts[i].request_id = 0;
        g.friend_message_contexts[i].user_id = entry->user_id;
        g.friend_remove_contexts[i].request_id = 0;
        g.friend_remove_contexts[i].user_id = entry->user_id;
        add_icon_button(box, AROMA_ICON_CHAT, "Message friend",
                        message_x, button_y, 48, on_friend_message,
                        &g.friend_message_contexts[i], BUTTON_TYPE_TONAL);
        add_icon_button(box, AROMA_ICON_DELETE, "Remove friend",
                        remove_x, button_y, 48, on_friend_remove,
                        &g.friend_remove_contexts[i], BUTTON_TYPE_TEXT);
        if (stacked || verify_x >= text_x + 48) {
            add_icon_button(box,
                            verified ? AROMA_ICON_VPN_KEY
                                     : AROMA_ICON_VERIFIED_USER,
                            verified ? "View key" : "Verify friend",
                            verify_x, button_y, 48, on_friend_verify_clicked,
                            &g.friend_remove_contexts[i],
                            BUTTON_TYPE_OUTLINED);
        }
        y += card_height + 8;
    }
    if (g.outgoing_count > 0) {
        if (g.friend_count == 0)
            y += 26;
        snprintf(heading, sizeof(heading), "Sent requests · %d",
                 g.outgoing_count);
        add_label(g.friends_list, heading, 4, y,
                  LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
        y += 26;
        for (int i = 0; i < g.outgoing_count; ++i) {
            AromaNode *box = list_box(g.friends_list, &chunk, width, 12);
            FriendEntry *entry = &g.outgoing[i];
            add_card(box, 0, y, width, 62, COLOR_SURFACE, 10.0f);
            char name[64];
            snprintf(name, sizeof(name), "%.26s", entry->name);
            add_label(box, name, 10, y + 8,
                      LABEL_STYLE_LABEL_SMALL, g.body_font, COLOR_TEXT);
            char subtitle[80];
            snprintf(subtitle, sizeof(subtitle), "@%.26s · pending",
                     entry->username[0] ? entry->username : "user");
            add_label(box, subtitle, 10, y + 30,
                      LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
            g.friend_cancel_contexts[i].request_id = entry->request_id;
            g.friend_cancel_contexts[i].user_id = entry->user_id;
            add_icon_button(box, AROMA_ICON_CLOSE, "Cancel request",
                            width - 52, y + 10, 44, on_friend_cancel,
                            &g.friend_cancel_contexts[i],
                            BUTTON_TYPE_OUTLINED);
            y += 70;
        }
    }
    aroma_container_set_content_size(g.friends_list, dp(width),
                                     dp(y + 12));
    aroma_container_set_scroll(g.friends_list, 0, 0);
    aroma_node_invalidate(g.friends_list);
    aroma_ui_request_redraw(NULL);
}

 bool on_friends_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (!g.friends_sheet || !g.friends_username)
        return true;
    aroma_textbox_set_text(g.friends_username, "");
    aroma_textbox_set_error(g.friends_username, false, NULL);
    if (g.backend.ready)
        refresh_friends();
    else
        rebuild_friends_list();
    open_sheet(g.friends_sheet);
    set_status("Friends");
    return true;
}