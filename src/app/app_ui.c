#include "app_state.h"

int g_android_top_inset = 0;
int g_android_bottom_inset = 0;

App g;
int g_pending_voice_channel = -1;
ActivityContext g_activity_contexts[CHANNEL_LIMIT];
int g_activity_count;
AromaWebRtc *g_rtc = NULL;
bool g_typing_in_channel[CHANNEL_LIMIT] = {0};
uint64_t g_typing_end_time = 0;
bool g_message_read[CHANNEL_LIMIT][MESSAGE_LIMIT] = {0};
AromaNode *g_typing_label = NULL;

ArmedDelete s_armed = {-1, 0, 0};
uint64_t s_nuclear_armed_at = 0;
AromaNode *s_nuclear_button = NULL;
SheetMessage s_sheet_msg = {-1, -1, 0};
HistoryState s_history;

AromaNode *s_tor_main;
AromaNode *s_tor_friends;
AromaNode *s_tor_setup;
AromaNode *s_splash, *s_splash_art, *s_splash_note, *s_splash_skip;
AromaNode *s_splash_bar;
bool s_splash_on;
NatState s_tor_state = NAT_OFF;
int s_tor_percent;

bool s_locked;
AromaNode *s_lock;

AromaNode *s_spinner;
AromaNode *s_notifications_button;
AromaNode *s_clear_activity;
AromaNode *s_fp_status, *s_pin_status, *s_pin_button;
AromaNode *s_info_sheet, *s_message_sheet, *s_message_actions, *s_presence_sheet;
AromaNode *s_friend_qr_sheet;
AromaNode *s_friend_qr_canvas;
AromaNode *s_friend_qr_label;
AromaNode *s_friend_qr_label2;
AromaNode *s_friend_qr_hint;
AromaNode *s_friend_qr_button;
int s_friend_qr_size = 180;
AromaNode *s_header_more_button;
AromaNode *s_header_info_button;
AromaNode *s_header_call_button;
AromaNode *s_rail_new_server, *s_list_new_server;
AromaNode *s_call_sheet;
AromaNode *s_request_sheet;
int s_request_id;
AromaNode *s_mention_buttons[3], *s_mention_banner;
char s_mention_names[3][48];
int s_mention_channel;
int s_call_channel;
AromaNode *s_refresh;
AromaNode *s_call_bar, *s_pins;
AromaNode *s_online_bar;
AromaNode *s_typing_bubble_label;
int s_chat_filter;
int s_list_top_offset;
bool s_collapsed[CHANNEL_LIMIT];

 int clamp_int(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}


 int scaled_font_size(int size)
{
    const char *value = getenv("AROMA_TEXT_SCALE");
    double scale = value ? atof(value) : 1.0;
    if (!(scale >= 0.9 && scale <= 1.25))
        scale = 1.0;
    return (int)(size * scale + 0.5);
}

 int dp(int value)
{
#ifdef __ANDROID__
    return aroma_android_dp_to_px(value);
#else
    return value;
#endif
}


 void set_status(const char *text)
{
    if (g.status) {
        aroma_label_set_text(g.status, text);
        aroma_ui_request_redraw(NULL);
    }
}

AromaNode *list_box(AromaNode *list, AromaNode **chunk, int width, int need)
{
    if (!*chunk || (*chunk)->child_count + need > AROMA_MAX_CHILD_NODES)
        *chunk = aroma_container_create(list, 0, 0, width, 1000000);
    return *chunk ? *chunk : list;
}

 void capture_root_node(AromaNode *parent, AromaNode *node)
{
    int page = g.captured_page;
    if (parent != g.root || !node || page < 0 || page >= CHAT_PAGE_COUNT)
        return;
    if (g.page_node_counts[page] >= CHAT_PAGE_NODE_LIMIT) {
        fprintf(stderr, "Too many root widgets in chat page %d\n", page);
        aroma_node_set_hidden(node, true);
        return;
    }
    g.page_nodes[page][g.page_node_counts[page]++] = node;
}

 void set_page_nodes_hidden(ChatPage page, bool hidden)
{
    if (page < 0 || page >= CHAT_PAGE_COUNT)
        return;
    for (int i = 0; i < g.page_node_counts[page]; ++i)
        aroma_node_set_hidden(g.page_nodes[page][i], hidden);
}

 void set_font(AromaNode *label, AromaFont *font, uint32_t color)
{
    if (!label)
        return;
    aroma_label_set_font(label, font);
    aroma_label_set_color(label, color);
}

 AromaNode *add_label(AromaNode *parent, const char *text, int x, int y,
                            AromaLabelStyle style, AromaFont *font,
                            uint32_t color)
{
    AromaNode *label = aroma_label_create(parent, text, x, y, style);
    capture_root_node(parent, label);
    set_font(label, font, color);
    return label;
}

 AromaNode *add_card(AromaNode *parent, int x, int y, int width,
                           int height, uint32_t color, float radius);

 void add_bubble(AromaNode *row, int x, int y, int width, int height,
                       uint32_t color, float radius)
{
    AromaNode *card = add_card(row, x, y, width, height, color, radius);
    float limit = (width < height ? width : height) / 2.0f;
    if (radius > limit)
        radius = limit;
#ifdef __ANDROID__
    radius = aroma_android_dp_to_px_f(radius);
#endif
    if (card)
        aroma_card_set_corner_radius(card, radius);
}

 AromaNode *add_card(AromaNode *parent, int x, int y, int width,
                           int height, uint32_t color, float radius)
{

    if (radius > 0) {
        int limit = (width < height ? width : height) / 2;

        if (radius >= limit)
            radius = limit;
        else
            radius = radius <= 4 ? 4 : radius <= 12 ? 12
                   : radius <= 20 ? 16 : 28;
        if (radius > limit)
            radius = limit;
    }
    AromaNode *card = aroma_card_create(parent, x, y, width, height,
                                        CARD_TYPE_FILLED);
    capture_root_node(parent, card);
    if (card) {
        aroma_card_set_colors(card, color, 0);
#ifdef __ANDROID__

        radius = aroma_android_dp_to_px_f(radius);
#endif
        aroma_card_set_corner_radius(card, radius);
    }
    return card;
}

#ifndef AROMA_ICON_FORUM
#define AROMA_ICON_FORUM "\xee\x82\xbf"
#endif
#ifndef AROMA_ICON_SEND
#define AROMA_ICON_SEND "\xee\x85\xa3"
#endif
#ifndef AROMA_ICON_ATTACH_FILE
#define AROMA_ICON_ATTACH_FILE "\xee\x88\xa6"
#endif
#ifndef AROMA_ICON_PERSON_ADD
#define AROMA_ICON_PERSON_ADD "\xee\x9f\xbe"
#endif
#ifndef AROMA_ICON_ADD
#define AROMA_ICON_ADD "\xee\x85\x85"
#endif
#ifndef AROMA_ICON_MIC
#define AROMA_ICON_MIC "\xee\x80\xa9"
#endif
#ifndef AROMA_ICON_MIC_OFF
#define AROMA_ICON_MIC_OFF "\xee\x80\xab"
#endif
#ifndef AROMA_ICON_VIDEOCAM
#define AROMA_ICON_VIDEOCAM "\xee\x81\x8b"
#endif
#ifndef AROMA_ICON_VIDEOCAM_OFF
#define AROMA_ICON_VIDEOCAM_OFF "\xee\x81\x8c"
#endif
#ifndef AROMA_ICON_HEADSET
#define AROMA_ICON_HEADSET "\xee\x8c\x90"
#endif
#ifndef AROMA_ICON_HEADSET_OFF
#define AROMA_ICON_HEADSET_OFF "\xee\x8c\xba"
#endif
#ifndef AROMA_ICON_NOTIFICATIONS
#define AROMA_ICON_NOTIFICATIONS "\xee\x9f\xb4"
#endif
#ifndef AROMA_ICON_WHATSHOT
#define AROMA_ICON_WHATSHOT "\xee\xa0\x8e"
#endif
#ifndef AROMA_ICON_LOCK
#define AROMA_ICON_LOCK "\xee\xa2\x97"
#endif
#ifndef AROMA_ICON_SETTINGS
#define AROMA_ICON_SETTINGS "\xee\xa2\xb8"
#endif
#ifndef AROMA_ICON_CHAT
#define AROMA_ICON_CHAT "\xee\x82\xb7"
#endif
#ifndef AROMA_ICON_CALL_END
#define AROMA_ICON_CALL_END "\xee\x82\xb1"
#endif

#ifndef AROMA_ICON_ARROW_BACK
#define AROMA_ICON_ARROW_BACK "\xee\x97\x84"
#endif
#ifndef AROMA_ICON_INFO
#define AROMA_ICON_INFO "\xee\xa2\x8e"
#endif
#ifndef AROMA_ICON_REPLY
#define AROMA_ICON_REPLY "\xee\x85\x9e"
#endif
#ifndef AROMA_ICON_MORE_HORIZ
#define AROMA_ICON_MORE_HORIZ "\xee\x97\x93"
#endif
#ifndef AROMA_ICON_EDIT
#define AROMA_ICON_EDIT "\xee\x8f\x89"
#endif
#ifndef AROMA_ICON_OPEN_IN_NEW
#define AROMA_ICON_OPEN_IN_NEW "\xee\xa2\x9e"
#endif
#ifndef AROMA_ICON_CHECK
#define AROMA_ICON_CHECK "\xee\x97\x8a"
#endif
#ifndef AROMA_ICON_CLOSE
#define AROMA_ICON_CLOSE "\xee\x97\x8d"
#endif
#ifndef AROMA_ICON_NOTIFICATIONS_OFF
#define AROMA_ICON_NOTIFICATIONS_OFF "\xee\x9f\xb6"
#endif


 void set_button_font_keep_size(AromaNode *button, AromaFont *font)
{
    if (!button)
        return;
    AromaRect *rect = aroma_node_get_rect(button);
    int width = rect ? rect->width : 0;
    int height = rect ? rect->height : 0;
    aroma_button_set_font(button, font);
    rect = aroma_node_get_rect(button);
    if (rect) {
        if (width > 0)
            rect->width = width;
        if (height > 0)
            rect->height = height;
        aroma_node_invalidate(button);
    }
}


 void set_button_icon(AromaNode *button, const char *icon,
                            const char *name)
{
    (void)name;
    if (!button)
        return;
    set_button_font_keep_size(button, g.icon_font);
    aroma_button_set_label(button, icon);
}

 void on_backend_busy(bool busy)
{
    if (!s_spinner || !g.window)
        return;
    aroma_node_set_hidden(s_spinner, !busy);
    aroma_node_invalidate(s_spinner);
    aroma_ui_request_redraw(NULL);
    aroma_ui_render(g.window);
}

 bool close_sheets(void)
{
    bool closed = false;
    AromaNode *const sheets[] = {
        g.invite_sheet, g.channels_sheet, g.actions_sheet, g.members_sheet,
        g.create_room_sheet, g.new_channel_sheet, g.edit_sheet, g.attach_sheet, g.friends_sheet,
        g.room_details_sheet, s_info_sheet,
        s_message_sheet, g.forward_dialog, s_presence_sheet, s_friend_qr_sheet,
        s_call_sheet, s_request_sheet, s_blocked_sheet, s_report_sheet,
        s_legal_sheet};
    for (size_t i = 0; i < sizeof(sheets) / sizeof(sheets[0]); ++i) {
        if (sheets[i] && aroma_bottom_sheet_is_open(sheets[i])) {
            aroma_bottom_sheet_hide(sheets[i]);
            closed = true;
        }
    }
    return closed;
}

 void open_sheet(AromaNode *sheet)
{
    if (!sheet)
        return;
    close_sheets();
    aroma_bottom_sheet_show(sheet);
}


static void on_call_dismissed(void *user_data)
{
    (void)user_data;
    ringtone_stop();
    p2p_decline_call(s_call_channel);
}

static void on_sheet_dismiss(void *user_data)
{
    if (user_data && user_data == s_call_sheet)
        on_call_dismissed(NULL);
    aroma_bottom_sheet_hide((AromaNode *)user_data);
}

 int sheet_content_width(void)
{
    int width = g.screen_width - (g.mobile_layout ? 48 : 96);
    return width > 520 ? 520 : (width < 220 ? 220 : width);
}


 AromaNode *make_sheet(const char *title, const char *message,
                             int content_height, const char *dismiss)
{
    int height = content_height + 168;
    if (height > g.screen_height - 16)
        height = g.screen_height - 16;
    AromaNode *sheet = aroma_bottom_sheet_create(g.root, height,
                                                 AROMA_BOTTOM_SHEET_MODAL);
    if (!sheet)
        return NULL;
    aroma_bottom_sheet_set_title(sheet, title);
    aroma_bottom_sheet_set_message(sheet, message);
    aroma_bottom_sheet_set_font(sheet, g.body_font);
    aroma_bottom_sheet_set_draggable(sheet, true);
    aroma_bottom_sheet_set_dismiss_on_scrim(sheet, true);
    if (!aroma_bottom_sheet_add_action(sheet, dismiss, on_sheet_dismiss,
                                       sheet) ||
        !aroma_bottom_sheet_setup_events(sheet, aroma_ui_request_redraw, NULL))
        return NULL;
    aroma_bottom_sheet_hide(sheet);
    return sheet;
}


 void add_avatar(AromaNode *parent, const char *name, int x, int y,
                       int size, int seed)
{
    static const uint32_t tints[] = {0xFF0842A0, 0xFF004A77, 0xFF763300,
                                     0xFF0F5223, 0xFF633B48};
    char initial[5] = {0};
    size_t n = name && name[0] ? 1 : 0;
    while (n && n < 4 && ((unsigned char)name[n] & 0xC0) == 0x80)
        ++n;
    if (n)
        memcpy(initial, name, n);
    else
        initial[0] = '?';
    add_card(parent, x, y, size, size, tints[(unsigned)seed % 5], size / 2.0f);
    add_label(parent, initial, x + size / 2 - 5, y + size / 2 - 10,
              LABEL_STYLE_LABEL_MEDIUM, g.body_font, 0xFFFFFFFF);
}

 void make_scrollable(AromaNode *node)
{
    aroma_container_set_scrollable(node, true);
    aroma_container_set_scroll_direction(node, AROMA_SCROLL_VERTICAL);
    aroma_container_set_clip_children(node, true);
    aroma_container_show_scrollbar(node, true);
    aroma_container_set_scrollbar_color(node, COLOR_OUTLINE);
}


 void set_button_colors(AromaNode *node, uint32_t idle, uint32_t text)
{
    if (!node || !node->node_widget_ptr)
        return;
    AromaButton *b = (AromaButton *)node->node_widget_ptr;
    uint32_t pressed = idle;
    b->shadow_color = 0;


    if (b->type == BUTTON_TYPE_TEXT || b->type == BUTTON_TYPE_OUTLINED)
        pressed = (idle & 0x00FFFFFFu) | 0x01000000u;
    aroma_button_set_colors(node, idle, idle, pressed, text);
}

 void set_button_type(AromaNode *node, AromaButtonType type)
{
    AromaTheme theme = aroma_theme_get_global();
    uint32_t idle = theme.colors.surface, text = theme.colors.primary;
    aroma_button_set_type(node, type);
    if (type == BUTTON_TYPE_TONAL) {
        idle = theme.colors.primary_light;
    } else if (type == BUTTON_TYPE_FILLED) {
        idle = theme.colors.primary;
        text = theme.colors.surface;
    } else if (type == BUTTON_TYPE_OUTLINED) {

        idle = COLOR_OUTLINE;
        text = COLOR_PRIMARY;
    }
    set_button_colors(node, idle, text);
}

 AromaNode *add_button(AromaNode *parent, const char *text, int x, int y,
                             int width, int height,
                             bool (*callback)(AromaNode *, void *),
                             void *user_data, AromaButtonType type)
{

    if (width != height && height >= 44 && height <= 48) {
        y += (height - 40) / 2;
        height = 40;
    }
    AromaNode *button = aroma_button_create(parent, text, x, y, width, height);
    if (!button)
        return NULL;
    capture_root_node(parent, button);

    aroma_node_set_accessibility_focusable(button, false);
    set_button_font_keep_size(button, g.body_font);
    set_button_type(button, type);
    aroma_button_set_on_click(button, callback, user_data);
    if (!aroma_button_setup_events(button, aroma_ui_request_redraw, NULL)) {
        fprintf(stderr, "Failed to register community chat button events\n");
        return NULL;
    }
    return button;
}

 AromaNode *add_icon_button(AromaNode *parent, const char *icon,
                                  const char *name, int x, int y, int size,
                                  bool (*callback)(AromaNode *, void *),
                                  void *user_data, AromaButtonType type)
{
    AromaNode *button = add_button(parent, icon, x, y, size, size, callback,
                                   user_data, type);
    set_button_icon(button, icon, name);
    return button;
}

 void add_centered(AromaNode *parent, int area_width, const char *text,
                         int y, AromaLabelStyle style, AromaFont *font,
                         uint32_t color)
{
    AromaNode *label = add_label(parent, text, 0, y, style, font, color);
    AromaRect *rect = label ? aroma_node_get_rect(label) : NULL;
    if (!rect)
        return;
    int width = font_width_dp(font, text, aroma_label_get_scale(label));
    if (width < area_width)
        rect->x += dp((area_width - width) / 2);
    aroma_node_invalidate(label);
}

 void add_centered_button(AromaNode *parent, int area_width,
                                const char *text, int y, int height,
                                bool (*callback)(AromaNode *, void *),
                                void *user_data, AromaButtonType type)
{
    int width = font_width_dp(g.body_font, text, 1.0f) + 48;
    if (width < 200)
        width = 200;
    if (width > area_width - 24)
        width = area_width - 24;
    add_button(parent, text, (area_width - width) / 2, y, width, height,
               callback, user_data, type);
}


 void add_empty_header(AromaNode *parent, int width, int y,
                             const char *icon, const char *title,
                             const char *body)
{
    add_card(parent, (width - 72) / 2, y, 72, 72, COLOR_SURFACE_HIGH, 36);
    add_centered(parent, width, icon,
                 y + (72 - font_line_height_dp(g.icon_font)) / 2,
                 LABEL_STYLE_LABEL_LARGE, g.icon_font, COLOR_PRIMARY);
    add_centered(parent, width, title, y + 92, LABEL_STYLE_LABEL_LARGE,
                 g.title_font, COLOR_TEXT);
    add_centered(parent, width, body, y + 126, LABEL_STYLE_LABEL_MEDIUM,
                 g.body_font, COLOR_MUTED);
}


 void add_friend_action(AromaNode *parent, int width, int y)
{
    if (g.friend_count <= 0) {
        add_centered_button(parent, width, "Add a friend", y, 48,
                            on_friends_clicked, NULL, BUTTON_TYPE_FILLED);
        return;
    }
    static FriendActionContext context;
    char label[64] = "Choose a friend";
    if (g.friend_count == 1) {
        context.user_id = g.friends[0].user_id;
        snprintf(label, sizeof(label), "Message %.24s", g.friends[0].name);
        if (font_width_dp(g.body_font, label, 1.0f) > width - 48)
            snprintf(label, sizeof(label), "Send a message");
    }
    add_centered_button(parent, width, label, y, 48,
                        g.friend_count == 1 ? on_friend_message
                                            : on_friends_clicked,
                        g.friend_count == 1 ? &context : NULL,
                        BUTTON_TYPE_FILLED);
}


 void show_empty_state(const char *icon, const char *title,
                             const char *body, bool actions)
{
    int height = actions ? 260 : 152;
    int y = g.chat_height > height + 32 ? (g.chat_height - height) / 2 : 16;
    add_empty_header(g.messages, g.chat_width, y, icon, title, body);
    if (actions) {
        add_friend_action(g.messages, g.chat_width, y + 164);
        if (g.friend_count <= 0 && !g.direct_mode)
            add_centered_button(g.messages, g.chat_width, "Create a server",
                                y + 216, 44, on_new_room_clicked, NULL,
                                BUTTON_TYPE_TEXT);
    }
    int content = y + height + 16;
    if (content < g.chat_height)
        content = g.chat_height;
    aroma_container_set_content_size(g.messages, dp(g.chat_width),
                                     dp(content));
    aroma_container_set_scroll(g.messages, 0, 0);
}


 void show_list_empty_state(int list_w, bool searching)
{
    const char *icon = AROMA_ICON_WHATSHOT;
    const char *title = "Welcome to Ember";
    const char *body = g.friend_count > 0 ? "Start a chat or create a server."
                                          : "Add a friend or create a server.";
    if (searching) {
        icon = AROMA_ICON_SEARCH;
        title = "No matches";
        body = "Try another search.";
    } else if (s_chat_filter == 1) {
        icon = AROMA_ICON_CHAT;
        title = "No direct messages";
        body = "Chats with friends show up here.";
    } else if (s_chat_filter == 2) {
        icon = AROMA_ICON_FORUM;
        title = "No rooms yet";
        body = "Create a server for your group.";
    }
    int height = searching ? 152 : s_chat_filter == 0 ? 260 : 212;
    int top = s_list_top_offset;
    int view_h = g.screen_height - g.nav_bar_height - 172;
    int space = view_h - 80;
    int y = top + (space > height + 16 ? (space - height) / 2 : 8);
    add_empty_header(g.channel_list, list_w, y, icon, title, body);
    if (!searching) {
        if (s_chat_filter == 2) {
            add_centered_button(g.channel_list, list_w, "Create a server",
                                y + 164, 48, on_new_room_clicked, NULL,
                                BUTTON_TYPE_FILLED);
        } else {
            add_friend_action(g.channel_list, list_w, y + 164);
            if (s_chat_filter == 0)
                add_centered_button(g.channel_list, list_w, "Create a server",
                                    y + 216, 44, on_new_room_clicked, NULL,
                                    BUTTON_TYPE_TEXT);
        }
    }
    int content = y + height + 80;
    if (content < view_h)
        content = view_h;
    aroma_container_set_content_size(g.channel_list, dp(list_w), dp(content));
    aroma_container_set_scroll(g.channel_list, 0, 0);
}


 void set_node_y(AromaNode *node, int y)
{
    if (!node)
        return;
    AromaRect *r = aroma_node_get_rect(node);
    if (!r) return;
    int py = dp(y);
    if (r->y == py) return;
    r->y = py;
    aroma_node_invalidate(node);
}

 int font_width_dp(AromaFont *font, const char *text, float scale)
{
    if (!font || !text)
        return 0;
    int width = (int)(aroma_font_get_line_width(font, text) * scale);
#ifdef __ANDROID__
    width = aroma_android_px_to_dp(width);
#endif
    return width;
}

 int font_line_height_dp(AromaFont *font)
{
    if (!font)
        return 0;
    int height = aroma_font_get_line_height(font);
#ifdef __ANDROID__
    height = aroma_android_px_to_dp(height);
#endif
    return height;
}

 void center_label_x(AromaNode *label, int center_x, AromaFont *font)
{
    if (!label || !font)
        return;
    const char *text = aroma_label_get_text(label);
    if (!text)
        return;
    AromaRect *rect = aroma_node_get_rect(label);
    if (!rect)
        return;
    int width = font_width_dp(font, text, aroma_label_get_scale(label));
    int target = dp(center_x - width / 2);
    if (rect->x == target)
        return;
    rect->x = target;
    aroma_node_invalidate(label);
}

 void add_page_heading(const char *title, const char *subtitle,
                             int page)
{
    g.captured_page = page;
    const int page_x = g.rail_width;
    int width = g.screen_width - page_x;
    int page_height =
        g.screen_height - (g.mobile_layout ? g.nav_bar_height : 0);
    add_card(g.root, page_x, 0, width, page_height, COLOR_CANVAS, 0);
    add_label(g.root, title, page_x + 18, 14, LABEL_STYLE_LABEL_LARGE,
              g.title_font, COLOR_TEXT);
    add_label(g.root, subtitle, page_x + 18, 38,
              LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
    add_card(g.root, page_x, 58, width, 1, COLOR_LINE, 0);
}


 bool text_is_blank(const char *text)
{
    return !text || strspn(text, " \t\r\n") == strlen(text);
}


char s_friend_code[1024];
 bool copy_to_clipboard(const char *text)
{
    aroma_set_clipboard_text(text);
    return true;
}


 bool build_ui(void)
{
    g.root = (AromaNode *)g.window;
    aroma_node_set_hit_test_cb(g.root, allow_hit, NULL);
    aroma_event_set_global_key_handler(block_keys, NULL);
    g.captured_page = CHAT_PAGE_NONE;
    int sidebar_x = g.rail_width;
    int member_x = g.chat_x + g.chat_width;
    int compact_height = g.screen_height < 460;
    add_card(g.root, 0, 0, g.screen_width, g.screen_height, COLOR_CANVAS, 0);
#ifdef __ANDROID__
    if (g_android_top_inset > 0)
        add_card(g.root, 0, -g_android_top_inset, g.screen_width,
                 g_android_top_inset, COLOR_CANVAS, 0);
    if (g_android_bottom_inset > 0)
        add_card(g.root, 0, g.screen_height, g.screen_width,
                 g_android_bottom_inset, COLOR_CANVAS, 0);
#endif

    if (!g.mobile_layout) {
        int list_height =
            g.screen_height - (compact_height ? 156 : 216);
        if (list_height < (compact_height ? 72 : 110))
            list_height = compact_height ? 72 : 110;
        if (list_height > 440)
            list_height = 440;
        add_card(g.root, 0, 0, g.rail_width, g.screen_height, COLOR_RAIL, 0);
        add_card(g.root, sidebar_x, 0, g.sidebar_width, g.screen_height,
                 COLOR_SIDEBAR, 0);

        add_card(g.root, 10, 10, 32, 32, COLOR_PRIMARY_CONTAINER, 10.0f);
        add_label(g.root, "A", 20, 16, LABEL_STYLE_LABEL_LARGE, g.title_font,
                  COLOR_PRIMARY_DARK);
        AromaNode *rooms_button = add_button(
            g.root, "C", 4, compact_height ? 48 : 54, 44, compact_height ? 34 : 44,
            on_rooms_clicked, NULL, BUTTON_TYPE_TONAL);
        AromaNode *direct_button = add_button(
            g.root, "DM", 4, compact_height ? 84 : 102, 44, compact_height ? 34 : 44, on_dms_clicked,
            (void *)(intptr_t)1, BUTTON_TYPE_TEXT);
        AromaNode *new_room_button = add_button(
            g.root, "+", 4, compact_height ? 160 : 342, 44, compact_height ? 34 : 44,
            on_new_room_clicked, NULL, BUTTON_TYPE_TEXT);
        s_rail_new_server = new_room_button;
        int nav_y[CHAT_PAGE_COUNT];
        int nav_height;
        if (compact_height) {
            const int compact_nav_y[CHAT_PAGE_COUNT] = {
                48, 84, 120, 156, 192, 228
            };
            memcpy(nav_y, compact_nav_y, sizeof(nav_y));
            nav_height = 32;
        } else {
            const int regular_nav_y[CHAT_PAGE_COUNT] = {
                54, 102, 150, 198, 246, 294
            };
            memcpy(nav_y, regular_nav_y, sizeof(nav_y));
            nav_height = 44;
        }
        if (compact_height && new_room_button)
            aroma_node_set_hidden(new_room_button, true);
        const char *navigation_labels[CHAT_PAGE_COUNT] = {
            "C", "DM", "IN", "EX", "ST", "VC"
        };
        bool (*navigation_callbacks[CHAT_PAGE_COUNT])(
            AromaNode *, void *) = {
            on_rooms_clicked, on_dms_clicked, on_activity_clicked,
            NULL, on_settings_clicked, on_call_clicked
        };
        for (int i = CHAT_PAGE_ACTIVITY; i <= CHAT_PAGE_SETTINGS; ++i) {
            if (i == CHAT_PAGE_DISCOVER)
                continue;
            g.navigation_buttons[i] = add_button(
                g.root, navigation_labels[i], 4,
                nav_y[i > CHAT_PAGE_DISCOVER ? i - 1 : i], 44, nav_height,
                navigation_callbacks[i], NULL, BUTTON_TYPE_TEXT);
        }
        set_button_icon(g.navigation_buttons[CHAT_PAGE_SETTINGS],
                        AROMA_ICON_SETTINGS, "Settings");
        if (rooms_button)
            g.navigation_buttons[CHAT_PAGE_ROOMS] = rooms_button;
        if (direct_button)
            g.navigation_buttons[CHAT_PAGE_DIRECT_MESSAGES] = direct_button;
        set_button_icon(g.navigation_buttons[CHAT_PAGE_ACTIVITY],
                        AROMA_ICON_NOTIFICATIONS, "Activity");
        set_button_icon(rooms_button, AROMA_ICON_FORUM, "Servers and channels");
        set_button_icon(direct_button, AROMA_ICON_CHAT, "Direct messages");
        set_button_icon(new_room_button, AROMA_ICON_ADD, "Create a server");
        AromaNode *profile_button =
            compact_height
                ? NULL
                : add_button(g.root, "Me", 4, g.screen_height - 52, 44, 44,
                             on_settings_clicked, NULL, BUTTON_TYPE_TONAL);
        set_button_icon(profile_button, AROMA_ICON_PERSON_OUTLINE,
                        "Your profile and preferences");
        g.captured_page = CHAT_PAGE_ROOMS;
        if (compact_height) {
            new_room_button = add_button(
                g.root, "New", sidebar_x + g.sidebar_width - 60, 104, 52, 30,
                on_new_room_clicked, NULL, BUTTON_TYPE_TEXT);
            set_button_icon(new_room_button, AROMA_ICON_ADD, "Create a room");
            s_list_new_server = new_room_button;
        }

        add_label(g.root, "Ember", sidebar_x + 12, 16, LABEL_STYLE_LABEL_LARGE,
                  g.title_font, COLOR_TEXT);
        g.search = aroma_search_bar_create(g.root, sidebar_x + 10, 54,
                                           g.sidebar_width - 20, 44,
                                           "Search");
        if (!g.search) {
            fprintf(stderr, "Failed to create the community chat search field\n");
            return false;
        }
        capture_root_node(g.root, g.search);
        aroma_search_bar_set_font(g.search, g.small_font);
        aroma_search_bar_set_leading_icon(g.search, AROMA_ICON_SEARCH, g.icon_font);
        aroma_search_bar_set_on_change(g.search, on_search_changed, NULL);
        aroma_search_bar_set_on_submit(g.search, on_search_submit, NULL);
        if (!aroma_search_bar_setup_events(g.search, aroma_ui_request_redraw, NULL)) {
            fprintf(stderr, "Failed to register community chat search events\n");
            return false;
        }
        int room_list_y = compact_height ? 136 : 128;
        g.section_label = add_label(g.root, "CHANNELS", sidebar_x + 12,
                                    compact_height ? 112 : 106,
                                    LABEL_STYLE_LABEL_SMALL, g.small_font,
                                    COLOR_MUTED);
        g.channel_list = aroma_container_create(g.root, sidebar_x + 6, room_list_y,
                                                 g.sidebar_width - 12, list_height);
        if (!g.channel_list) {
            fprintf(stderr, "Failed to create the community chat room list\n");
            return false;
        }
        capture_root_node(g.root, g.channel_list);
        make_scrollable(g.channel_list);
        aroma_container_set_scroll_direction(g.channel_list,
                                             AROMA_SCROLL_VERTICAL);
        aroma_container_set_clip_children(g.channel_list, true);
        aroma_container_show_scrollbar(g.channel_list, false);
        if (!compact_height) {
            add_card(g.root, sidebar_x + 10, g.screen_height - 50,
                     g.sidebar_width - 20, 42, COLOR_SURFACE, 10.0f);
            g.sidebar_presence_dot = add_card(g.root, sidebar_x + 16,
                                              g.screen_height - 42, 24, 24,
                                              COLOR_SURFACE_HIGH, 12.0f);
            add_label(g.root, "?", sidebar_x + 24, g.screen_height - 37,
                      LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_GREEN);
            g.sidebar_account_name = add_label(
                g.root, g.account_display_name[0] ? g.account_display_name : "You",
                sidebar_x + 48, g.screen_height - 46,
                LABEL_STYLE_LABEL_MEDIUM, g.small_font, COLOR_TEXT);
            g.sidebar_presence = add_label(g.root, "Available",
                                           sidebar_x + 48, g.screen_height - 29,
                                           LABEL_STYLE_LABEL_SMALL, g.small_font,
                                           COLOR_GREEN);
        }
        if (g.screen_height >= 460)
            g.status = add_label(g.root, "Ready", sidebar_x + 12,
                                 g.screen_height - 70, LABEL_STYLE_LABEL_SMALL,
                                 g.small_font, COLOR_MUTED);
        if (g.status) {
        }
    } else {
        g.captured_page = CHAT_PAGE_ROOMS;
    }

    add_card(g.root, g.chat_x, 0, g.screen_width - g.chat_x, g.header_height,
             COLOR_SURFACE, 0);
    if (g.mobile_layout) {
        add_icon_button(g.root, AROMA_ICON_ARROW_BACK, "Back to chats", 4, 3,
                        44, on_back_to_chats, NULL, BUTTON_TYPE_TEXT);
    }
    int title_x = g.mobile_layout ? (g.chat_x + 52) : (g.chat_x + 14);
    int title_y = g.mobile_layout ? 14 : 8;
    int topic_y = g.mobile_layout ? 30 : 28;
    g.header_prefix = add_label(g.root, "#", title_x, title_y,
                                LABEL_STYLE_LABEL_LARGE, g.title_font,
                                COLOR_MUTED);
    aroma_node_set_hidden(g.header_prefix, true);
    g.header_title = add_label(g.root, "Messages",
                               title_x, title_y,
                               LABEL_STYLE_LABEL_LARGE, g.title_font, COLOR_TEXT);
    g.header_topic = add_label(g.root, "", title_x, topic_y,
                               LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
    bool compact_header = g.mobile_layout || g.chat_width < 460;
    if (g.mobile_layout || g.chat_width < 660)
        aroma_node_set_hidden(g.header_topic, true);
    int call_width = g.mobile_layout ? 44 : (compact_header ? 44 : 52);
    int invite_width = compact_header ? 50 : 58;
    int attach_width = compact_header ? 54 : 60;
    int call_x;
    int invite_x = 0;
    int attach_x = 0;
    int right_edge = g.screen_width - g.member_width - 8;
    if (g.mobile_layout) {
        int more_x = right_edge - 44;
        s_header_more_button = add_button(
            g.root, AROMA_ICON_MORE_VERT, more_x, 3, 44, 44,
            on_open_actions_sheet, NULL, BUTTON_TYPE_TONAL);
        if (s_header_more_button) {
            set_button_font_keep_size(s_header_more_button, g.icon_font);
        }
        call_x = right_edge - call_width;
        g.header_actions_x = call_x;
    } else if (compact_header) {
        call_x = right_edge - call_width;
        invite_x = call_x - 6 - invite_width;
        attach_x = invite_x - 6 - attach_width;
        g.header_actions_x = invite_x;
    } else {
        call_x = right_edge - call_width;
        invite_x = call_x - 6 - invite_width;
        attach_x = invite_x - 6 - attach_width;
        g.header_actions_x = attach_x;
    }
    if (g.header_actions_x - 50 > title_x + 72) {
        g.header_actions_x -= 50;
        s_header_info_button = add_icon_button(
            g.root, AROMA_ICON_INFO, "Conversation details",
            g.header_actions_x, 2, 44,
            g.mobile_layout ? on_info_clicked : on_room_details_clicked,
            NULL, BUTTON_TYPE_TEXT);
    }
    if (!g.mobile_layout) {
        g.invite_button = add_button(g.root, "Invite", invite_x, 2, invite_width, 44,
                                     on_invite_clicked, NULL, BUTTON_TYPE_TONAL);
        set_button_icon(g.invite_button, AROMA_ICON_PERSON_ADD, "Invite people");
        g.header_attach_button = add_button(
            g.root, "Attach", attach_x, 2, attach_width, 44,
            on_attach_clicked, NULL, BUTTON_TYPE_TEXT);
        set_button_icon(g.header_attach_button, AROMA_ICON_ATTACH_FILE,
                        "Attach a file");
        if (compact_header && g.header_attach_button)
            aroma_node_set_hidden(g.header_attach_button, true);
    }
    s_header_call_button = add_icon_button(
        g.root, AROMA_ICON_CALL, "Start a call",
        call_x + (call_width - 44) / 2, 2, 44, on_call_clicked, NULL,
        BUTTON_TYPE_TEXT);
    if (s_header_call_button)
        set_button_colors(s_header_call_button, COLOR_CANVAS, COLOR_PRIMARY);

    g.messages = aroma_container_create(g.root, g.chat_x, g.header_height,
                                         g.chat_width, g.chat_height);
    if (!g.messages) {
        fprintf(stderr, "Failed to create the community chat message list\n");
        return false;
    }
    capture_root_node(g.root, g.messages);
    make_scrollable(g.messages);
    aroma_container_set_scroll_direction(g.messages, AROMA_SCROLL_VERTICAL);
    aroma_container_set_clip_children(g.messages, true);
    aroma_container_show_scrollbar(g.messages, true);
    aroma_container_set_scrollbar_color(g.messages, COLOR_LINE);
    add_card(g.root, g.chat_x, g.composer_y - 6, g.chat_width, 1,
             COLOR_LINE, 0);
    int send_width = 44;
    int composer_x = g.mobile_layout ? (g.chat_x + 60) : (g.chat_x + 10);
    int send_x = g.chat_x + g.chat_width - send_width - 8;
    int composer_width = send_x - composer_x - 60;
    if (composer_width < (g.chat_width < 280 ? 72 : 120))
        composer_width = g.chat_width < 280 ? 72 : 120;
    if (g.mobile_layout) {
        AromaNode *plus_btn = add_button(
            g.root, "+", g.chat_x + 8, g.composer_y, 44, 44,
            on_open_actions_sheet, NULL, BUTTON_TYPE_TONAL);
        set_button_icon(plus_btn, AROMA_ICON_ADD, "Quick room actions");
    }
    g.composer = aroma_textbox_create_ex(g.root, composer_x, g.composer_y,
                                         composer_width, 44,
                                         NULL,
                                         AROMA_TEXTBOX_FILLED);
    if (!g.composer) {
        fprintf(stderr, "Failed to create the community chat composer\n");
        return false;
    }
    capture_root_node(g.root, g.composer);
    aroma_textbox_set_font(g.composer, g.body_font);
    aroma_textbox_set_placeholder(g.composer, "Write a message");
    aroma_textbox_set_max_length(g.composer, 255);
    aroma_textbox_set_on_text_changed(g.composer, on_composer_changed, NULL);
    aroma_textbox_set_on_submit(g.composer, on_submit, NULL);
    if (!aroma_textbox_setup_events_ex(g.composer, aroma_ui_request_redraw, NULL)) {
        fprintf(stderr, "Failed to register community chat composer events\n");
        return false;
    }
    g.mic_button = add_icon_button(g.root, AROMA_ICON_MIC, "Record voice message",
                                   send_x - 52, g.composer_y, 44,
                                   on_mic_clicked, NULL, BUTTON_TYPE_TONAL);
    g.send_button = add_icon_button(g.root, AROMA_ICON_SEND, "Send message",
                                    send_x, g.composer_y, send_width,
                                    on_send_clicked, NULL, BUTTON_TYPE_FILLED);
    if (!g.send_button) {
        fprintf(stderr, "Failed to create the community chat send button\n");
        return false;
    }
    set_button_colors(g.send_button, COLOR_PRIMARY, COLOR_ON_PRIMARY);
    aroma_button_set_disabled(g.send_button, true);
    {
        ChatPage page = g.captured_page;
        g.captured_page = CHAT_PAGE_NONE;
        int banner_w = g.chat_width - 16;
        if (banner_w < 160) {
            banner_w = g.chat_width;
            if (banner_w < 80)
                banner_w = 80;
        }
        g.reply_banner = aroma_container_create(
            g.root, g.chat_x + 8, g.composer_y - 54, banner_w, 46);
        if (g.reply_banner) {
            aroma_node_set_z_index(g.reply_banner, 45);
            add_card(g.reply_banner, 0, 0, banner_w, 46,
                     COLOR_SURFACE_HIGH, 12.0f);
            g.reply_banner_text = add_label(
                g.reply_banner, "", 12, 14, LABEL_STYLE_LABEL_SMALL,
                g.small_font, COLOR_TEXT);
            g.reply_cancel_button = add_icon_button(
                g.reply_banner, AROMA_ICON_CLOSE, "Cancel reply",
                banner_w - 44, 1, 44, on_cancel_reply_clicked, NULL,
                BUTTON_TYPE_TEXT);
            aroma_node_set_hidden(g.reply_banner, true);
        }
        g.attach_queue_strip = aroma_container_create(
            g.root, g.chat_x + 8, g.composer_y - 78, banner_w, 70);
        if (g.attach_queue_strip) {
            aroma_node_set_z_index(g.attach_queue_strip, 44);
            make_scrollable(g.attach_queue_strip);
            aroma_container_set_scroll_direction(g.attach_queue_strip,
                                                 AROMA_SCROLL_HORIZONTAL);
            aroma_container_set_clip_children(g.attach_queue_strip, true);
            aroma_node_set_hidden(g.attach_queue_strip, true);
        }
        g.captured_page = page;
    }
    {
        ChatPage page = g.captured_page;
        g.captured_page = CHAT_PAGE_NONE;
        int w = (g.chat_width - 32) / 3;
        for (int i = 0; i < 3; ++i) {
            s_mention_buttons[i] = add_button(
                g.root, "@", g.chat_x + 8 + i * (w + 8), g.composer_y - 54, w,
                44, on_mention_pick, (void *)(intptr_t)i, BUTTON_TYPE_FILLED);
            if (s_mention_buttons[i])
                aroma_node_set_z_index(s_mention_buttons[i], 50);
        }
        s_mention_banner = add_button(
            g.root, "Mention", g.chat_x + 8, g.header_height + 4,
            g.chat_width - 16, 44, on_mention_open, NULL, BUTTON_TYPE_FILLED);
        if (s_mention_banner)
            aroma_node_set_z_index(s_mention_banner, 50);
        hide_mention_nodes(true);
        g.captured_page = page;
    }
    g.xfer_bar = aroma_progressbar_create(g.root, g.chat_x, g.header_height - 4,
                                          g.chat_width, 4,
                                          PROGRESS_TYPE_DETERMINATE);
    if (g.xfer_bar) {
        aroma_node_set_z_index(g.xfer_bar, 60);
        aroma_node_set_hidden(g.xfer_bar, true);
    }

    if (g.mobile_layout) {
        g.status = add_label(g.root, "Chats", g.chat_x + 10,
                             g.composer_y + 48, LABEL_STYLE_LABEL_SMALL,
                             g.small_font, COLOR_MUTED);
        if (g.status) {
        }
        g.typing_label = add_label(g.root, "", g.chat_x + 160,
                                   g.composer_y + 48, LABEL_STYLE_LABEL_SMALL,
                                   g.small_font, COLOR_PRIMARY);
    } else if (!compact_height) {
        s_tor_main = add_label(g.root, "", composer_x + 4, g.composer_y + 48,
                  LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
        g.typing_label = add_label(g.root, "", composer_x + 230,
                                   g.composer_y + 48, LABEL_STYLE_LABEL_SMALL,
                                   g.small_font, COLOR_PRIMARY);
    }

    if (g.mobile_layout) {
        g.captured_page = CHAT_PAGE_NONE;
        const char *nav_labels[2] = {"Chats", "Settings"};
        const char *nav_icons[2] = {AROMA_ICON_CHAT, AROMA_ICON_SETTINGS};
        g.mobile_nav_bar = aroma_navigation_bar_create(
            g.root, 0, g.screen_height - g.nav_bar_height,
            g.screen_width, g.nav_bar_height, nav_labels, 2);
        if (!g.mobile_nav_bar) {
            fprintf(stderr, "Failed to create mobile navigation bar\n");
            return false;
        }
        aroma_navigation_bar_set_font(g.mobile_nav_bar, g.small_font);
        aroma_navigation_bar_set_icon_font(g.mobile_nav_bar, g.icon_font);
        for (int i = 0; i < 2; ++i) {
            aroma_navigation_bar_set_icon(g.mobile_nav_bar, i, nav_icons[i],
                                          g.icon_font);
        }
        aroma_navigation_bar_set_on_select(g.mobile_nav_bar,
                                           on_mobile_nav_selected, NULL);
        if (!aroma_navigation_bar_setup_events(g.mobile_nav_bar,
                                               aroma_ui_request_redraw, NULL)) {
            fprintf(stderr, "Failed to register mobile navigation bar events\n");
            return false;
        }

        g.captured_page = CHAT_PAGE_CHATS;
        add_page_heading("Chats", "", CHAT_PAGE_CHATS);
        s_tor_main = add_label(g.root, "", 18, 42, LABEL_STYLE_LABEL_SMALL,
                               g.small_font, COLOR_MUTED);
        AromaNode *bell = add_button(g.root, AROMA_ICON_NOTIFICATIONS,
                                     g.screen_width - 56, 6, 48, 48,
                                     on_activity_clicked, NULL,
                                     BUTTON_TYPE_TEXT);
        if (bell)
            set_button_font_keep_size(bell, g.icon_font);
        AromaNode *lock = add_button(g.root, AROMA_ICON_LOCK,
                                     g.screen_width - 108, 6, 48, 48,
                                     on_lock_app, NULL, BUTTON_TYPE_TEXT);
        if (lock)
            set_button_font_keep_size(lock, g.icon_font);
        g.search = aroma_search_bar_create(g.root, 16, 68,
                                           g.screen_width - 32, 48,
                                           "Search");
        g.section_label = add_label(g.root, "", 16, -40,
                                    LABEL_STYLE_LABEL_SMALL, g.small_font,
                                    COLOR_MUTED);
        g.channel_list_width = g.screen_width;
        static const char *const filters[] = {"All", "Direct", "Rooms"};
        AromaNode *filter = aroma_segmented_create_ex(
            g.root, 16, 124, g.screen_width - 32, 40, filters, 3, false);
        if (filter) {
            capture_root_node(g.root, filter);
            aroma_segmented_set_font(filter, g.small_font);
            aroma_segmented_set_item_selected(filter, 0, true);
            aroma_segmented_set_on_change(filter, on_filter_changed, NULL);
            aroma_segmented_setup_events(filter, aroma_ui_request_redraw, NULL);
        }
        int list_h = g.screen_height - g.nav_bar_height - 172;
        s_refresh = aroma_pull_to_refresh_create(g.root, 0, 172,
                                                 g.screen_width, list_h);
        if (!s_refresh)
            return false;
        capture_root_node(g.root, s_refresh);
        aroma_pull_to_refresh_set_on_refresh(s_refresh, on_pull_refresh, NULL);
        aroma_pull_to_refresh_setup_events(s_refresh, aroma_ui_request_redraw,
                                           NULL);
        g.channel_list = aroma_container_create(
            aroma_pull_to_refresh_get_content_area(s_refresh), 0, 0,
            g.screen_width, list_h);
        if (!g.search || !g.channel_list)
            return false;
        capture_root_node(g.root, g.search);
        aroma_search_bar_set_font(g.search, g.body_font);
        aroma_search_bar_set_leading_icon(g.search, AROMA_ICON_SEARCH,
                                       g.icon_font);
        aroma_search_bar_set_on_change(g.search, on_search_changed, NULL);
        aroma_search_bar_set_on_submit(g.search, on_search_submit, NULL);
        if (!aroma_search_bar_setup_events(g.search, aroma_ui_request_redraw,
                                           NULL))
            return false;
        make_scrollable(g.channel_list);
        aroma_container_set_scroll_direction(g.channel_list,
                                             AROMA_SCROLL_VERTICAL);
        aroma_container_set_clip_children(g.channel_list, true);
        AromaNode *fab = aroma_fab_create(
            g.root, g.screen_width - 80,
            g.screen_height - g.nav_bar_height - 72,
            AROMA_FAB_REGULAR,
            AROMA_FAB_TONAL);
        if (fab) {
            capture_root_node(g.root, fab);
            aroma_fab_set_icon(fab, AROMA_ICON_ADD, g.icon_font);
            aroma_fab_set_on_click(fab, on_new_room_clicked_fab, NULL);
            aroma_fab_setup_events(fab, aroma_ui_request_redraw, NULL);
        }
        s_call_bar = add_button(g.root, "In call - tap to return", 16,
                                g.screen_height - g.nav_bar_height - 72,
                                g.screen_width - 160, 56, on_return_to_call,
                                NULL, BUTTON_TYPE_TONAL);
        if (s_call_bar)
            aroma_node_set_hidden(s_call_bar, true);
        set_page_nodes_hidden(CHAT_PAGE_CHATS, true);
        g.captured_page = CHAT_PAGE_NONE;

        int sheet_inner_w = g.screen_width - 48;
        int channels_sheet_h =200;
        g.channels_sheet = aroma_bottom_sheet_create(
            g.root, channels_sheet_h, AROMA_BOTTOM_SHEET_MODAL);
        if (!g.channels_sheet) {
            fprintf(stderr, "Failed to create channels bottom sheet\n");
            return false;
        }
        aroma_bottom_sheet_set_title(g.channels_sheet, "New");
        aroma_bottom_sheet_set_message(g.channels_sheet, "");
        aroma_bottom_sheet_set_font(g.channels_sheet, g.body_font);
        aroma_bottom_sheet_set_draggable(g.channels_sheet, true);
        aroma_bottom_sheet_set_dismiss_on_scrim(g.channels_sheet, true);
        if (!aroma_bottom_sheet_add_action(g.channels_sheet, "New server",
                                           on_channels_sheet_new_room, NULL) ||
            !aroma_bottom_sheet_add_action(g.channels_sheet, "Done",
                                           on_channels_sheet_done, NULL) ||
            !aroma_bottom_sheet_setup_events(g.channels_sheet,
                                             aroma_ui_request_redraw, NULL)) {
            fprintf(stderr, "Failed to setup channels bottom sheet\n");
            return false;
        }
        AromaNode *channels_area =
            aroma_bottom_sheet_get_content_area(g.channels_sheet);
        if (channels_area) {
            add_button(channels_area, "Find people", 0, 0, sheet_inner_w, 48,
                       on_new_find_people, NULL, BUTTON_TYPE_FILLED);
        }

        g.actions_sheet = aroma_bottom_sheet_create(
            g.root, 460, AROMA_BOTTOM_SHEET_MODAL);
        if (!g.actions_sheet) {
            fprintf(stderr, "Failed to create actions bottom sheet\n");
            return false;
        }
        aroma_bottom_sheet_set_title(g.actions_sheet, "Channel tools");
        aroma_bottom_sheet_set_message(g.actions_sheet, "");
        aroma_bottom_sheet_set_font(g.actions_sheet, g.body_font);
        aroma_bottom_sheet_set_draggable(g.actions_sheet, true);
        aroma_bottom_sheet_set_dismiss_on_scrim(g.actions_sheet, true);
        if (!aroma_bottom_sheet_add_action(g.actions_sheet, "Close",
                                           on_actions_sheet_done, NULL) ||
            !aroma_bottom_sheet_setup_events(g.actions_sheet,
                                             aroma_ui_request_redraw, NULL)) {
            fprintf(stderr, "Failed to setup actions bottom sheet\n");
            return false;
        }


        g.captured_page = CHAT_PAGE_ROOMS;
        AromaNode *title_tap = add_button(g.root, "", 56, 4,
                                          g.header_actions_x - 60, 48,
                                          on_info_clicked, NULL,
                                          BUTTON_TYPE_TEXT);
        g.captured_page = CHAT_PAGE_NONE;

        int info_w = sheet_content_width();
        int pins_h = clamp_int(g.screen_height - 420, 80, 220);
        s_info_sheet = make_sheet("Details", "", 176 + pins_h, "Close");
        if (!s_info_sheet)
            return false;
        static const char *const actions[] = {"Call", "Members",
                                              "Invite people", "Add friend",
                                              "Unfriend"};
        AromaNode *area = aroma_bottom_sheet_get_content_area(s_info_sheet);
        int half = (info_w - 8) / 2;
        for (int i = 0; area && i < 5; ++i)
            add_button(area, actions[i], (i % 2) * (half + 8), (i / 2) * 56,
                       half, 48, on_info_action, (void *)(intptr_t)i,
                       BUTTON_TYPE_TONAL);
        if (area) {
            s_pins = aroma_container_create(area, 0, 176, info_w, pins_h);
            if (s_pins) {
                make_scrollable(s_pins);
                aroma_container_set_scroll_direction(s_pins,
                                                     AROMA_SCROLL_VERTICAL);
                aroma_container_set_clip_children(s_pins, true);
            }
        }
        AromaNode *actions_sheet_area =
            aroma_bottom_sheet_get_content_area(g.actions_sheet);
        int actions_h = clamp_int(g.screen_height - 220, 120, 280);
        AromaNode *actions_area =
            actions_sheet_area
                ? aroma_container_create(actions_sheet_area, 0, 0,
                                         sheet_inner_w, actions_h)
                : NULL;
        if (actions_area) {
            make_scrollable(actions_area);
            aroma_container_set_content_size(actions_area, dp(sheet_inner_w),
                                             dp(448));
        }
        if (actions_area) {
            int half_w = (sheet_inner_w - 8) / 2;
            AromaNode *gal_btn = add_button(
                actions_area, "Gallery", 0, 0, half_w, 48,
                on_action_sheet_gallery, NULL, BUTTON_TYPE_FILLED);
            set_button_icon(gal_btn, AROMA_ICON_PHOTO_LIBRARY, "Gallery");
            AromaNode *cam_btn = add_button(
                actions_area, "Camera", half_w + 8, 0, half_w, 48,
                on_action_sheet_camera, NULL, BUTTON_TYPE_FILLED);
            set_button_icon(cam_btn, AROMA_ICON_PHOTO_CAMERA, "Camera");
            add_button(actions_area, "Tic-Tac-Toe", 0, 56, half_w, 48,
                       (bool (*)(AromaNode *, void *))on_action_sheet_ttt, NULL,
                       BUTTON_TYPE_TONAL);
            add_button(actions_area, "Chess", half_w + 8, 56, half_w, 48,
                       (bool (*)(AromaNode *, void *))on_action_sheet_chess, NULL,
                       BUTTON_TYPE_TONAL);
            add_button(actions_area, "Attach file", 0, 112, sheet_inner_w, 48,
                       on_action_sheet_attach, NULL, BUTTON_TYPE_TONAL);
            add_button(actions_area, "Invite people", 0, 168, sheet_inner_w, 48,
                       on_action_sheet_invite, NULL, BUTTON_TYPE_TONAL);
            add_button(actions_area, "Add friend", 0, 224,
                       sheet_inner_w, 48, on_friends_clicked, NULL,
                       BUTTON_TYPE_TONAL);
            add_button(actions_area, "Members & room info", 0, 280,
                       sheet_inner_w, 48, on_action_sheet_members, NULL,
                       BUTTON_TYPE_OUTLINED);
            add_button(actions_area, "Voice & video call", 0, 336,
                       sheet_inner_w, 48, on_action_sheet_voice, NULL,
                       BUTTON_TYPE_TONAL);
            add_button(actions_area, "Unfriend", 0, 392, sheet_inner_w, 48,
                       on_unfriend_chat, NULL, BUTTON_TYPE_TEXT);
        }

        g.members_sheet = aroma_bottom_sheet_create(
            g.root, 420, AROMA_BOTTOM_SHEET_MODAL);
        if (!g.members_sheet) {
            fprintf(stderr, "Failed to create members bottom sheet\n");
            return false;
        }
        aroma_bottom_sheet_set_title(g.members_sheet, "Members & room info");
        aroma_bottom_sheet_set_message(g.members_sheet, "");
        aroma_bottom_sheet_set_font(g.members_sheet, g.body_font);
        aroma_bottom_sheet_set_draggable(g.members_sheet, true);
        aroma_bottom_sheet_set_dismiss_on_scrim(g.members_sheet, true);
        if (!aroma_bottom_sheet_add_action(g.members_sheet, "Done",
                                           on_members_sheet_done, NULL) ||
            !aroma_bottom_sheet_setup_events(g.members_sheet,
                                             aroma_ui_request_redraw, NULL)) {
            fprintf(stderr, "Failed to setup members bottom sheet\n");
            return false;
        }
        AromaNode *members_area =
            aroma_bottom_sheet_get_content_area(g.members_sheet);
        if (members_area) {
            g.members_header = add_label(
                members_area, "Members", 2, 0,
                LABEL_STYLE_LABEL_MEDIUM, g.body_font, COLOR_TEXT);
            g.members_list = aroma_container_create(
                members_area, 0, 24, sheet_inner_w, 238);
            if (g.members_list) {
                make_scrollable(g.members_list);
                aroma_container_set_scroll_direction(g.members_list,
                                                     AROMA_SCROLL_VERTICAL);
                aroma_container_set_clip_children(g.members_list, true);
                aroma_container_show_scrollbar(g.members_list, false);
            }
        }
    }

    if (!g.mobile_layout && g.member_width > 0) {
        add_card(g.root, member_x, 0, g.member_width, g.screen_height,
                 COLOR_SIDEBAR, 0);
        g.members_header = add_label(
            g.root, "Members", member_x + 24, 28,
            LABEL_STYLE_LABEL_LARGE, g.title_font, COLOR_TEXT);
        g.members_list = aroma_container_create(
            g.root, member_x + 12, 74, g.member_width - 24, 336);
        if (g.members_list) {
            capture_root_node(g.root, g.members_list);
            make_scrollable(g.members_list);
            aroma_container_set_scroll_direction(g.members_list,
                                                 AROMA_SCROLL_VERTICAL);
            aroma_container_set_clip_children(g.members_list, true);
            aroma_container_show_scrollbar(g.members_list, false);
        }
        add_button(g.root, "View room details", member_x + 24, 426,
                   g.member_width - 48, 44, on_room_details_clicked, NULL,
                   BUTTON_TYPE_OUTLINED);
    }

    int invite_sheet_height = g.screen_height - (compact_height ? 16 : 24);
    if (invite_sheet_height > 700)
        invite_sheet_height = 700;
    if (invite_sheet_height < 520)
        invite_sheet_height = 520;
    g.invite_sheet = aroma_bottom_sheet_create(
        g.root, invite_sheet_height, AROMA_BOTTOM_SHEET_MODAL);
    if (!g.invite_sheet) {
        fprintf(stderr, "Failed to create the community chat bottom sheet\n");
        return false;
    }
    aroma_bottom_sheet_set_title(g.invite_sheet, "Invite people");
    aroma_bottom_sheet_set_message(
        g.invite_sheet,
        "Scan this QR code, or copy the invite.");
    aroma_bottom_sheet_set_font(g.invite_sheet, g.body_font);
    aroma_bottom_sheet_set_draggable(g.invite_sheet, true);
    aroma_bottom_sheet_set_dismiss_on_scrim(g.invite_sheet, true);
    if (!aroma_bottom_sheet_add_action(g.invite_sheet, "Done", on_sheet_done,
                                       NULL) ||
        !aroma_bottom_sheet_setup_events(g.invite_sheet,
                                         aroma_ui_request_redraw, NULL)) {
        fprintf(stderr, "Failed to register community chat sheet events\n");
        return false;
    }
    AromaNode *invite_content =
        aroma_bottom_sheet_get_content_area(g.invite_sheet);
    if (!invite_content) {
        fprintf(stderr, "Failed to create the invitation form area\n");
        return false;
    }
    int form_width = g.mobile_layout ? (g.screen_width - 48) : (g.screen_width - 96);
    if (form_width > 520)
        form_width = 520;
    if (form_width < 220)
        form_width = 220;
    int qr_y = 0;
    int qr_size = form_width - 24;
    if (qr_size > 200)
        qr_size = 200;
    int max_qr = invite_sheet_height - 168 - 124;
    if (qr_size > max_qr)
        qr_size = max_qr;
    if (qr_size < 88)
        qr_size = 88;
    g.invite_qr_size = qr_size;
    int qr_x = (form_width - qr_size) / 2;
    if (qr_x < 0)
        qr_x = 0;
    g.invite_qr_canvas =
        aroma_video_create(invite_content, NULL, qr_x, qr_y, qr_size,
                           qr_size);
    if (!g.invite_qr_canvas) {
        fprintf(stderr, "Failed to create the invite QR canvas\n");
        return false;
    }
    aroma_video_set_show_controls(g.invite_qr_canvas, false);
    aroma_video_set_scale_mode(g.invite_qr_canvas, AROMA_IMAGE_SCALE_COVER);
    uint32_t invite_muted = aroma_theme_get_global().colors.text_secondary;
    g.invite_qr_url = add_label(invite_content, "", 0,
                                qr_y + qr_size + 8,
                                LABEL_STYLE_LABEL_MEDIUM, g.body_font,
                                invite_muted);
    g.invite_qr_url2 = add_label(invite_content, "", 0,
                                 qr_y + qr_size + 28,
                                 LABEL_STYLE_LABEL_MEDIUM, g.body_font,
                                 invite_muted);
    g.invite_qr_hint = add_label(invite_content,
                                 "Scan to join this community", 0,
                                 qr_y + qr_size + 48,
                                 LABEL_STYLE_LABEL_MEDIUM, g.body_font,
                                 invite_muted);
    add_button(invite_content, "Copy invite", 0, qr_y + qr_size + 76,
               form_width, 44, on_copy_invite, NULL, BUTTON_TYPE_FILLED);
    hide_invite_qr();

    int dialog_form_width = sheet_content_width();
    g.dialog_form_width = dialog_form_width;
    g.create_room_sheet = make_sheet(
        "Create a server", "Name your new community.", 248, "Cancel");
    if (!g.create_room_sheet) {
        fprintf(stderr, "Failed to create the new room sheet\n");
        return false;
    }
    AromaNode *create_room_content =
        aroma_bottom_sheet_get_content_area(g.create_room_sheet);
    if (!create_room_content) {
        fprintf(stderr, "Failed to create the new room form area\n");
        return false;
    }
    g.create_room_name = aroma_textbox_create_ex(
        create_room_content, 0, 0, dialog_form_width, 52, "Server name",
        AROMA_TEXTBOX_OUTLINED);
    g.create_room_topic = aroma_textbox_create_ex(
        create_room_content, 0, 80, dialog_form_width, 52,
        "Description (optional)",
        AROMA_TEXTBOX_OUTLINED);
    if (!g.create_room_name || !g.create_room_topic) {
        fprintf(stderr, "Failed to create new room form fields\n");
        return false;
    }
    aroma_textbox_set_font(g.create_room_name, g.body_font);
    aroma_textbox_set_font(g.create_room_topic, g.body_font);
    aroma_textbox_set_max_length(g.create_room_name, 99);
    aroma_textbox_set_max_length(g.create_room_topic, 150);
    if (!aroma_textbox_setup_events_ex(g.create_room_name,
                                       aroma_ui_request_redraw, NULL) ||
        !aroma_textbox_setup_events_ex(g.create_room_topic,
                                       aroma_ui_request_redraw, NULL)) {
        fprintf(stderr, "Failed to register new room form events\n");
        return false;
    }
    g.create_room_submit_button = add_button(
        create_room_content, "Create server", 0, 164, dialog_form_width, 48,
        on_create_room_submit, NULL, BUTTON_TYPE_FILLED);
    if (!g.create_room_submit_button) {
        fprintf(stderr, "Failed to create the new room submit button\n");
        return false;
    }

    g.new_channel_sheet = make_sheet(
        "Add a channel", "Name it, then pick a type.", 230, "Cancel");
    if (!g.new_channel_sheet)
        return false;
    AromaNode *channel_form =
        aroma_bottom_sheet_get_content_area(g.new_channel_sheet);
    if (!channel_form)
        return false;
    g.new_channel_name = aroma_textbox_create_ex(
        channel_form, 0, 0, dialog_form_width, 52, "Channel name",
        AROMA_TEXTBOX_OUTLINED);
    if (!g.new_channel_name)
        return false;
    aroma_textbox_set_font(g.new_channel_name, g.body_font);
    aroma_textbox_set_max_length(g.new_channel_name, 40);
    if (!aroma_textbox_setup_events_ex(g.new_channel_name,
                                       aroma_ui_request_redraw, NULL) ||
        !add_button(channel_form, "Add text channel", 0, 76,
                    dialog_form_width, 48, on_create_channel_submit,
                    (void *)(intptr_t)0, BUTTON_TYPE_FILLED) ||
        !add_button(channel_form, "Add voice channel", 0, 132,
                    dialog_form_width, 48, on_create_channel_submit,
                    (void *)(intptr_t)1, BUTTON_TYPE_TONAL))
        return false;

    g.edit_sheet = make_sheet("Edit message", "", 132, "Cancel");
    if (!g.edit_sheet) {
        fprintf(stderr, "Failed to create the edit message sheet\n");
        return false;
    }
    AromaNode *edit_content =
        aroma_bottom_sheet_get_content_area(g.edit_sheet);
    if (!edit_content) {
        fprintf(stderr, "Failed to create the edit message form area\n");
        return false;
    }
    if (!add_button(edit_content, "Save", 0, 80, dialog_form_width, 48,
                    on_save_edit_clicked, NULL, BUTTON_TYPE_FILLED))
        return false;
    g.edit_input = aroma_textbox_create_ex(
        edit_content, 0, 0, dialog_form_width, 52, "Message text",
        AROMA_TEXTBOX_OUTLINED);
    if (!g.edit_input) {
        fprintf(stderr, "Failed to create the edit message field\n");
        return false;
    }
    aroma_textbox_set_font(g.edit_input, g.body_font);
    aroma_textbox_set_max_length(g.edit_input, 255);
    aroma_textbox_set_on_submit(g.edit_input, on_edit_submit, NULL);
    if (!aroma_textbox_setup_events_ex(g.edit_input, aroma_ui_request_redraw,
                                       NULL)) {
        fprintf(stderr, "Failed to register edit message events\n");
        return false;
    }

    s_request_sheet = make_sheet("Friend request", "", 112, "Later");
    AromaNode *request_content = s_request_sheet
        ? aroma_bottom_sheet_get_content_area(s_request_sheet) : NULL;
    if (request_content) {
        add_button(request_content, "Accept", 0, 0, sheet_content_width(), 48,
                   on_request_answer, (void *)(intptr_t)1, BUTTON_TYPE_FILLED);
        add_button(request_content, "Decline", 0, 56, sheet_content_width(), 48,
                   on_request_answer, NULL, BUTTON_TYPE_TONAL);
    }

    s_call_sheet = make_sheet("Incoming call", "", 56, "Dismiss");
    AromaNode *call_content =
        s_call_sheet ? aroma_bottom_sheet_get_content_area(s_call_sheet) : NULL;
    if (s_call_sheet)
        aroma_bottom_sheet_set_on_dismiss(s_call_sheet, on_call_dismissed, NULL);
    if (call_content)
        add_button(call_content, "Join call", 0, 0, sheet_content_width(), 48,
                   on_join_call, NULL, BUTTON_TYPE_FILLED);
    if (!g.mobile_layout && g.room_details_sheet)
        (void)aroma_bottom_sheet_add_action(g.room_details_sheet, "Unfriend",
                                            on_unfriend_action, NULL);

    g.attach_sheet = make_sheet("Attach", "", 184, "Cancel");
    if (!g.attach_sheet) {
        fprintf(stderr, "Failed to create the attachment sheet\n");
        return false;
    }
    AromaNode *attach_content =
        aroma_bottom_sheet_get_content_area(g.attach_sheet);
    if (!attach_content) {
        fprintf(stderr, "Failed to create the attachment form area\n");
        return false;
    }
    if (!add_button(attach_content, "Upload", 0, 80, dialog_form_width, 48,
                    on_upload_clicked, NULL, BUTTON_TYPE_FILLED))
        return false;
    g.attach_path = aroma_textbox_create_ex(
        attach_content, 0, 0, dialog_form_width, 52, "File path",
        AROMA_TEXTBOX_OUTLINED);
    if (!g.attach_path) {
        fprintf(stderr, "Failed to create the attachment path field\n");
        return false;
    }
    aroma_textbox_set_font(g.attach_path, g.body_font);
    aroma_textbox_set_max_length(g.attach_path, 512);
    aroma_textbox_set_on_submit(g.attach_path, on_attach_submit, NULL);
    if (!aroma_textbox_setup_events_ex(g.attach_path, aroma_ui_request_redraw,
                                       NULL)) {
        fprintf(stderr, "Failed to register attachment events\n");
        return false;
    }
    AromaNode *clear_attachments = add_button(
        attach_content, "Clear pending files", 0, 136, dialog_form_width, 44,
        on_clear_attachments_clicked, NULL, BUTTON_TYPE_TEXT);

    int friends_content_height = clamp_int(g.screen_height - 140, 320, 540);
    int friends_list_height = friends_content_height - 212;
    if (friends_list_height < 120)
        friends_list_height = 120;
    g.friends_sheet = make_sheet("Friends", "", friends_content_height, "Close");
    if (!g.friends_sheet) {
        fprintf(stderr, "Failed to create the friends sheet\n");
        return false;
    }
    AromaNode *friends_content =
        aroma_bottom_sheet_get_content_area(g.friends_sheet);
    if (!friends_content) {
        fprintf(stderr, "Failed to create the friends form area\n");
        return false;
    }
    s_tor_friends = add_label(friends_content, "", 0, 0,
                              LABEL_STYLE_LABEL_SMALL, g.small_font,
                              COLOR_MUTED);
    g.friends_username = aroma_textbox_create_ex(
        friends_content, 0, 28, dialog_form_width - 88, 48,
        "Code, invite or username",
        AROMA_TEXTBOX_OUTLINED);
    if (g.friends_username)
        aroma_textbox_set_max_length(g.friends_username, 511);
    if (!g.friends_username) {
        fprintf(stderr, "Failed to create the friend username field\n");
        return false;
    }
    aroma_textbox_set_font(g.friends_username, g.body_font);
    aroma_textbox_set_on_submit(g.friends_username,
                                on_friend_username_submit, NULL);
    if (!aroma_textbox_setup_events_ex(g.friends_username,
                                       aroma_ui_request_redraw, NULL)) {
        fprintf(stderr, "Failed to register friend username events\n");
        return false;
    }
    if (!add_button(friends_content, "Paste", dialog_form_width - 80, 30, 80,
                    44, on_paste_friend_code, NULL, BUTTON_TYPE_TONAL)) {
        fprintf(stderr, "Failed to create the paste button\n");
        return false;
    }
    g.friends_submit_button = add_button(
        friends_content, "Add friend", 0, 100, dialog_form_width, 44,
        on_friend_request_add, NULL, BUTTON_TYPE_FILLED);
    if (!g.friends_submit_button) {
        fprintf(stderr, "Failed to create the friend request button\n");
        return false;
    }
    int qr_btn_w = (dialog_form_width - 8) / 2;
    if (!add_button(friends_content, "Scan QR", 0, 152, qr_btn_w, 40,
                    on_scan_friend_qr, NULL, BUTTON_TYPE_TONAL)) {
        fprintf(stderr, "Failed to create the scan button\n");
        return false;
    }
    add_button(friends_content, "My friend code", qr_btn_w + 8, 152, qr_btn_w, 40,
               on_friend_my_qr_clicked, NULL, BUTTON_TYPE_TONAL);
    g.friends_list = aroma_container_create(
        friends_content, 0, 204, dialog_form_width, friends_list_height);
    if (!g.friends_list) {
        fprintf(stderr, "Failed to create the friends list\n");
        return false;
    }
    make_scrollable(g.friends_list);
    aroma_container_set_scroll_direction(g.friends_list,
                                         AROMA_SCROLL_VERTICAL);
    aroma_container_set_clip_children(g.friends_list, true);
    rebuild_friends_list();

    s_friend_qr_sheet = make_sheet("Friend code", "", 344, "Close");
    if (!s_friend_qr_sheet) {
        fprintf(stderr, "Failed to create the friend QR sheet\n");
        return false;
    }
    AromaNode *friend_qr_content =
        aroma_bottom_sheet_get_content_area(s_friend_qr_sheet);
    if (friend_qr_content) {
        int qr_size = dialog_form_width - 24;
        if (qr_size > 200) qr_size = 200;
        if (qr_size < 120) qr_size = 120;
        s_friend_qr_size = qr_size;
        int qr_x = (dialog_form_width - qr_size) / 2;
        if (qr_x < 0) qr_x = 0;
        s_friend_qr_canvas = aroma_video_create(
            friend_qr_content, NULL, qr_x, 0, qr_size, qr_size);
        if (s_friend_qr_canvas) {
            aroma_video_set_show_controls(s_friend_qr_canvas, false);
            aroma_video_set_scale_mode(s_friend_qr_canvas, AROMA_IMAGE_SCALE_COVER);
        }
        uint32_t qr_muted = aroma_theme_get_global().colors.text_secondary;
        s_friend_qr_label = add_label(friend_qr_content, "", 0, qr_size + 10,
                                      LABEL_STYLE_LABEL_SMALL, g.small_font,
                                      qr_muted);
        s_friend_qr_label2 = add_label(friend_qr_content, "", 0, qr_size + 28,
                                       LABEL_STYLE_LABEL_SMALL, g.small_font,
                                       qr_muted);
        s_friend_qr_hint = add_label(
            friend_qr_content,
            "Show this QR or send your code.",
            0, qr_size + 52, LABEL_STYLE_LABEL_SMALL, g.small_font,
            qr_muted);
        s_friend_qr_button = add_button(friend_qr_content, "Copy friend code",
                   0, qr_size + 72, dialog_form_width, 48,
                   on_copy_friend_code, NULL, BUTTON_TYPE_FILLED);
    }

    g.room_details_sheet = make_sheet("Room details", "", 48, "Close");
    s_presence_sheet = make_sheet("Presence", "", 168, "Cancel");

    s_message_sheet = make_sheet("Message", "", 200, "Close");
    int forward_list_height = clamp_int(g.screen_height - 360, 140, 320);
    g.forward_dialog = make_sheet("Forward to", "", forward_list_height,
                                  "Cancel");
    if (!g.room_details_sheet || !s_presence_sheet || !s_message_sheet ||
        !g.forward_dialog) {
        fprintf(stderr, "Failed to create the community chat sheets\n");
        return false;
    }
    AromaNode *forward_area =
        aroma_bottom_sheet_get_content_area(g.forward_dialog);
    if (forward_area) {
        g.forward_list = aroma_container_create(
            forward_area, 0, 0, dialog_form_width, forward_list_height);
        if (!g.forward_list) {
            fprintf(stderr, "Failed to create the forward list\n");
            return false;
        }
        make_scrollable(g.forward_list);
        aroma_container_set_scroll_direction(g.forward_list,
                                             AROMA_SCROLL_VERTICAL);
        aroma_container_set_clip_children(g.forward_list, true);
    }
    AromaNode *presence_area =
        aroma_bottom_sheet_get_content_area(s_presence_sheet);
    static const char *const presence_actions[] = {"Available", "Busy",
                                                   "Away"};
    for (int i = 0; presence_area && i < 3; ++i)
        add_button(presence_area, presence_actions[i], 0, i * 56,
                   dialog_form_width, 48, on_set_presence,
                   (void *)(intptr_t)i, BUTTON_TYPE_TONAL);
    AromaNode *message_area =
        aroma_bottom_sheet_get_content_area(s_message_sheet);

    int actions_height = g.screen_height - 16 - 200;
    if (actions_height > 168)
        actions_height = 168;
    else if (actions_height < 48)
        actions_height = 48;
    if (message_area)
        s_message_actions = aroma_container_create(message_area, 0, 0,
                                                   dialog_form_width,
                                                   actions_height);
    if (!s_message_actions)
        return false;
    make_scrollable(s_message_actions);
    close_sheets();
    aroma_bottom_sheet_hide(g.invite_sheet);

    build_activity_page();
    build_settings_page();
    build_voice_page();
    update_header();
    update_composer_placeholder();
    rebuild_channels();
    rebuild_messages();
    rebuild_members_panel();


    g.auth_page = aroma_container_create(g.root, 0, 0, g.screen_width,
                                         g.screen_height + 80);
    if (!g.auth_page) {
        fprintf(stderr, "Failed to create auth page\n");
        return false;
    }
    aroma_node_set_z_index(g.auth_page, 100);
    make_scrollable(g.auth_page);
    aroma_container_set_scroll_direction(g.auth_page, AROMA_SCROLL_VERTICAL);
    aroma_container_set_clip_children(g.auth_page, false);

    int auth_width = g.screen_width - 48;
    if (auth_width > 400)
        auth_width = 400;
    if (auth_width < 240)
        auth_width = 240;
    int auth_x = (g.screen_width - auth_width) / 2;
    int center_x = g.screen_width / 2;
    g.auth_center_x = center_x;
    g.auth_form_width = auth_width;
    bool show_card = g.screen_width >= 600 && g.screen_height >= 560;
    int card_width = auth_width + 48;

    int card_height = g.screen_height - 48;
    if (card_height < 720)
        card_height = 720;
    int top_margin = 24;
    int card_x = (g.screen_width - card_width) / 2;
    int card_y = (g.screen_height - card_height) / 2;
    if (card_y < top_margin)
        card_y = top_margin;
    int content_bottom = card_y + card_height + 88;
    int content_height = g.screen_height + 80;
    if (content_height < content_bottom)
        content_height = content_bottom;
    aroma_container_set_content_size(g.auth_page, dp(g.screen_width),
                                     dp(content_height));
    add_card(g.auth_page, 0, 0,
             g.screen_width > 1200 ? g.screen_width : 1200,
             content_height > 2400 ? content_height : 2400,
             COLOR_CANVAS, 0);
    if (show_card) {
        add_card(g.auth_page, card_x - 1, card_y - 1, card_width + 2,
                 card_height + 2, COLOR_SURFACE_OUTLINE, 29.0f);
        add_card(g.auth_page, card_x, card_y, card_width, card_height,
                 COLOR_SURFACE, 28.0f);
    }

    AromaFont *headline_font =
        g.headline_font ? g.headline_font : g.title_font;
    s_setup_count[0] = s_setup_count[1] = 0;


    AromaFont *logo_font = g.logo_icon_font ? g.logo_icon_font : g.icon_font;
    setup_node(0, add_card(g.auth_page, center_x - 36, card_y + 32, 72, 72,
                           COLOR_PRIMARY_CONTAINER, 24.0f));
    AromaNode *mark = setup_node(0, add_auth_text(
        g.auth_page, AROMA_ICON_WHATSHOT, 0,
        card_y + 68 - font_line_height_dp(logo_font) / 2,
        LABEL_STYLE_LABEL_LARGE, logo_font, COLOR_PRIMARY));
    center_label_x(mark, center_x, logo_font);
    AromaNode *welcome = setup_node(0, add_auth_text(
        g.auth_page, "Welcome to Ember", 0, card_y + 128,
        LABEL_STYLE_LABEL_LARGE, headline_font, COLOR_TEXT));
    center_label_x(welcome, center_x, headline_font);
    AromaNode *tagline = setup_node(0, add_auth_text(
        g.auth_page, "Talk directly with your friends.", 0, card_y + 172,
        LABEL_STYLE_LABEL_LARGE, g.body_font, COLOR_MUTED));
    center_label_x(tagline, center_x, g.body_font);

    static const char *const points[3][3] = {
        {AROMA_ICON_LOCK, "Connects through Tor", "No router setup needed"},
        {AROMA_ICON_PERSON_OUTLINE, "No sign-up", "No email or phone number"},
        {AROMA_ICON_PERSON_ADD, "Add friends by code",
         "Share yours to connect"}};
    for (int i = 0; i < 3; ++i) {
        int y = card_y + 224 + i * 68;
        setup_node(0, add_card(g.auth_page, auth_x, y, 44, 44,
                               COLOR_SURFACE_HIGH, 22.0f));
        setup_node(0, add_label(g.auth_page, points[i][0], auth_x + 10,
                                y + 10, LABEL_STYLE_LABEL_LARGE, g.icon_font,
                                COLOR_PRIMARY));
        setup_node(0, add_label(g.auth_page, points[i][1], auth_x + 60, y + 2,
                                LABEL_STYLE_LABEL_MEDIUM, g.body_font,
                                COLOR_TEXT));
        setup_node(0, add_label(g.auth_page, points[i][2], auth_x + 60, y + 24,
                                LABEL_STYLE_LABEL_SMALL, g.small_font,
                                COLOR_MUTED));
    }
    setup_node(0, add_button(g.auth_page, "Get started", auth_x, card_y + 452,
                             auth_width, 56, on_setup_step,
                             (void *)(intptr_t)1, BUTTON_TYPE_FILLED));


    setup_node(1, add_button(g.auth_page, "Back", auth_x, card_y + 16, 72, 44,
                             on_setup_step, (void *)(intptr_t)0,
                             BUTTON_TYPE_TEXT));
    AromaNode *theme_title = setup_node(1, add_auth_text(
        g.auth_page, "Choose a theme", 0, card_y + 96,
        LABEL_STYLE_LABEL_LARGE, headline_font, COLOR_TEXT));
    center_label_x(theme_title, center_x, headline_font);
    AromaNode *theme_hint = setup_node(1, add_auth_text(
        g.auth_page, "You can change it later in Settings.", 0, card_y + 140,
        LABEL_STYLE_LABEL_LARGE, g.body_font, COLOR_MUTED));
    center_label_x(theme_hint, center_x, g.body_font);
    for (int i = 0; i < PALETTE_COUNT; ++i)
        s_theme_buttons[i] = setup_node(1, add_button(
            g.auth_page, PALETTES[i].name, auth_x, card_y + 188 + i * 64,
            auth_width, 52, on_theme_pick, (void *)(intptr_t)i,
            BUTTON_TYPE_FILLED));
    setup_node(1, add_button(g.auth_page, "Continue", auth_x, card_y + 452,
                             auth_width, 56, on_setup_step,
                             (void *)(intptr_t)2, BUTTON_TYPE_FILLED));


    setup_node(2, add_button(g.auth_page, "Back", auth_x, card_y + 16, 72, 44,
                             on_setup_step, (void *)(intptr_t)1,
                             BUTTON_TYPE_TEXT));
    setup_node(2, add_card(g.auth_page, center_x - 36, card_y + 40, 72, 72,
                           COLOR_PRIMARY_CONTAINER, 36.0f));
    s_setup_initial = setup_node(2, add_auth_text(
        g.auth_page, "?", 0,
        card_y + 76 - font_line_height_dp(g.title_font) / 2,
        LABEL_STYLE_LABEL_LARGE, g.title_font, COLOR_ON_PRIMARY_CONTAINER));
    center_label_x(s_setup_initial, center_x, g.title_font);
    g.auth_title = setup_node(2, add_auth_text(
        g.auth_page, "Create your profile", 0, card_y + 128,
        LABEL_STYLE_LABEL_LARGE, headline_font, COLOR_TEXT));
    center_label_x(g.auth_title, center_x, headline_font);
    g.auth_message = setup_node(2, add_auth_text(
        g.auth_page, "This is how friends will see you.", 0, card_y + 172,
        LABEL_STYLE_LABEL_LARGE, g.body_font, COLOR_MUTED));
    center_label_x(g.auth_message, center_x, g.body_font);

    int form_y = card_y + 208;
    g.auth_form_y = form_y;
    g.account_name = aroma_textbox_create_ex(
        g.auth_page, auth_x, form_y, auth_width, 56, "Display name",
        AROMA_TEXTBOX_OUTLINED);
    g.account_username = aroma_textbox_create_ex(
        g.auth_page, auth_x, form_y + 80, auth_width, 56,
        "Username (optional)", AROMA_TEXTBOX_OUTLINED);
    g.account_about = aroma_textbox_create_ex(
        g.auth_page, auth_x, form_y + 160, auth_width, 56,
        "About (optional)", AROMA_TEXTBOX_OUTLINED);
    if (!g.account_name || !g.account_username || !g.account_about) {
        fprintf(stderr, "Failed to create account form fields\n");
        return false;
    }
    aroma_textbox_set_font(g.account_name, g.body_font);
    aroma_textbox_set_font(g.account_username, g.body_font);
    aroma_textbox_set_font(g.account_about, g.body_font);
    aroma_textbox_set_max_length(g.account_name, 63);
    aroma_textbox_set_max_length(g.account_username, 32);
    aroma_textbox_set_max_length(g.account_about, 80);
    aroma_textbox_set_leading_icon(g.account_name, AROMA_ICON_PERSON_OUTLINE,
                                   g.icon_font);
    if (!aroma_textbox_setup_events_ex(g.account_name,
                                       aroma_ui_request_redraw, NULL) ||
        !aroma_textbox_setup_events_ex(g.account_username,
                                       aroma_ui_request_redraw, NULL) ||
        !aroma_textbox_setup_events_ex(g.account_about,
                                       aroma_ui_request_redraw, NULL)) {
        fprintf(stderr, "Failed to register setup form events\n");
        return false;
    }
    aroma_textbox_set_on_text_changed(g.account_name, on_setup_name_changed,
                                      NULL);
    aroma_textbox_set_on_submit(g.account_name, on_auth_field_submit, NULL);
    aroma_textbox_set_on_submit(g.account_username, on_auth_field_submit,
                                NULL);
    aroma_textbox_set_on_submit(g.account_about, on_auth_field_submit, NULL);

    g.terms_checkbox = aroma_checkbox_create(
        g.auth_page, "I am 18+ and accept the Terms", auth_x,
        form_y + 224, auth_width, 32);
    if (!g.terms_checkbox) {
        fprintf(stderr, "Failed to create the terms checkbox\n");
        return false;
    }
    aroma_checkbox_set_font(g.terms_checkbox, g.small_font);
    aroma_checkbox_setup_events(g.terms_checkbox, aroma_ui_request_redraw,
                                NULL);
    g.account_submit_button = add_button(
        g.auth_page, "Create account", auth_x, form_y + 264, auth_width, 56,
        on_account_submit, NULL, BUTTON_TYPE_FILLED);
    if (!g.account_submit_button) {
        fprintf(stderr, "Failed to create the setup button\n");
        return false;
    }
    setup_node(2, g.account_name);
    setup_node(2, g.account_username);
    setup_node(2, g.account_about);
    setup_node(2, g.account_submit_button);
    setup_node(2, g.terms_checkbox);
    setup_node(2, add_button(g.auth_page, "Read Terms & Guidelines", auth_x,
                             card_y + 588, auth_width, 40,
                             on_open_community_guidelines, NULL,
                             BUTTON_TYPE_TEXT));
    aroma_node_set_hidden(g.auth_page, true);

    if (g.backend.ready) {
        show_page(g.channel_count > 0 ? (g.mobile_layout ? CHAT_PAGE_CHATS : CHAT_PAGE_ROOMS)
                                      : (g.mobile_layout ? CHAT_PAGE_CHATS : CHAT_PAGE_ROOMS));
    } else if (!g.backend_available) {
        enter_test_mode();
    } else {
        set_auth_status("", false);
        show_page(CHAT_PAGE_ROOMS);
        show_auth_page();
    }

    g.captured_page = CHAT_PAGE_NONE;

    s_spinner = aroma_loading_create(g.root, g.screen_width / 2 - 24,
                                     g.screen_height / 2 - 24, 24, 4,
                                     COLOR_PRIMARY);
    if (s_spinner) {
        aroma_node_set_hidden(s_spinner, true);
        p2p_set_busy_hook(on_backend_busy);
    }

    g.captured_page = CHAT_PAGE_NONE;
    s_wipe = add_card(g.root, 0, 0, g.screen_width, g.screen_height,
                      COLOR_CANVAS, 0);
    if (s_wipe) {
        aroma_node_set_z_index(s_wipe, 800);
        aroma_node_set_hidden(s_wipe, true);
    }
    if (!viewer_build() || !games_build_ui() || !splash_build() || !lock_build())
        return false;
    lock_show();
    aroma_ui_set_back_callback(on_app_back, NULL);
    return true;
}

 void destroy_fonts(void)
{
    aroma_font_destroy(g.headline_font);
    aroma_font_destroy(g.title_font);
    aroma_font_destroy(g.body_font);
    aroma_font_destroy(g.small_font);
    aroma_font_destroy(g.icon_font);
    aroma_font_destroy(g.logo_icon_font);
}