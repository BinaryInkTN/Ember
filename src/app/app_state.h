#ifndef APP_STATE_H
#define APP_STATE_H

#include <aroma.h>
#include "aroma_animation.h"

#include "p2p.h"
#include "media_io.h"
#include "aec.h"
#include "audio_devices.h"
#include "noise_suppress.h"
#include "ringtone.h"
#include "games.h"
#include "android_audio.h"
#ifndef __EMSCRIPTEN__
#include "nat.h"
#endif
#include "qr_code.h"
#include "qr_scan.h"
#include "roboto_font.h"
#include "webrtc_engine.h"

#include <ctype.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <math.h>
#include <stdatomic.h>
#include <pthread.h>
#include <time.h>
#include "voice_note.h"
#include "aroma_file_dialog.h"
#ifndef __EMSCRIPTEN__
#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#else
#include <sys/wait.h>
#endif
#include <unistd.h>
#endif
#ifdef __ANDROID__
#include <android_native_app_glue.h>
#include <aroma_android.h>
#include <sys/stat.h>
#endif
#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#endif

#define APP_WIDTH 390
#define APP_HEIGHT 680
#ifdef __ANDROID__
extern int g_android_top_inset;
extern int g_android_bottom_inset;
enum {
    MIC_PERM_IDLE = 0,
    MIC_PERM_PENDING = 1,
    MIC_PERM_GRANTED = 2,
    MIC_PERM_DENIED = 3
};
enum {
    MIC_ACTION_NONE = 0,
    MIC_ACTION_VOICE_NOTE = 1,
    MIC_ACTION_JOIN_CALL = 2
};
enum {
    PICKER_IDLE = 0,
    PICKER_OPEN = 1,
    PICKER_READY = 2,
    PICKER_CANCELLED = 3
};
extern atomic_int s_android_picker_state;
#endif
#define CHANNEL_LIMIT 64 /* all servers and DMs together */
#define MESSAGE_LIMIT 32
#define PENDING_ATTACHMENT_LIMIT 10
#define FRIEND_LIMIT 24
#define BLOCKED_LIMIT 64
#define REQUEST_LIMIT 16
#define GUILD_LIMIT 16
#define CHAT_PAGE_COUNT 7
#define CHAT_PAGE_NODE_LIMIT 256
/* Returns a sub-container of `list` with room for `need` more nodes, so long
   lists stay within AromaUI's AROMA_MAX_CHILD_NODES. Set *chunk to NULL
   whenever `list` is cleared. */
AromaNode *list_box(AromaNode *list, AromaNode **chunk, int width, int need);
#define DELETE_CONFIRM_MS 4000
#define HISTORY_STEP (MESSAGE_LIMIT / 2)
#define HISTORY_EDGE_PX 40
#define ICON_PLAY "\xee\x80\xb7"
#define ICON_STOP "\xee\x81\x87"
#define CHAT_ANIM_MS 220
#ifndef AROMA_ICON_HEADSET_OFF
#define AROMA_ICON_HEADSET_OFF "\xee\x8c\xba"
#endif

typedef struct {
    const char *name;
    uint32_t canvas, on_primary, rail, sidebar, surface, high, hover, line;
    uint32_t primary, primary_dark, container, on_container, text, muted;
    uint32_t green, outline, error, on_error, warn, secondary, surface_outline;
} Palette;

extern const Palette PALETTES[];
extern const int PALETTE_COUNT;
extern int s_palette;

#define COLOR_CANVAS (PALETTES[s_palette].canvas)
#define COLOR_ON_PRIMARY (PALETTES[s_palette].on_primary)
#define COLOR_RAIL (PALETTES[s_palette].rail)
#define COLOR_SIDEBAR (PALETTES[s_palette].sidebar)
#define COLOR_SURFACE (PALETTES[s_palette].surface)
#define COLOR_SURFACE_HIGH (PALETTES[s_palette].high)
#define COLOR_SURFACE_HOVER (PALETTES[s_palette].hover)
#define COLOR_LINE (PALETTES[s_palette].line)
#define COLOR_PRIMARY (PALETTES[s_palette].primary)
#define COLOR_PRIMARY_DARK (PALETTES[s_palette].primary_dark)
#define COLOR_PRIMARY_CONTAINER (PALETTES[s_palette].container)
#define COLOR_ON_PRIMARY_CONTAINER (PALETTES[s_palette].on_container)
#define COLOR_TEXT (PALETTES[s_palette].text)
#define COLOR_MUTED (PALETTES[s_palette].muted)
#define COLOR_GREEN (PALETTES[s_palette].green)
#define COLOR_OUTLINE (PALETTES[s_palette].outline)
#define COLOR_ERROR (PALETTES[s_palette].error)
#define COLOR_ON_ERROR (PALETTES[s_palette].on_error)
#define COLOR_WARN (PALETTES[s_palette].warn)
#define COLOR_SECONDARY (PALETTES[s_palette].secondary)
#define COLOR_SURFACE_OUTLINE (PALETTES[s_palette].surface_outline)

enum { PAINT_LABEL, PAINT_CARD, PAINT_BUTTON };

typedef struct ChatMessage {
    int id;
    int sender_id;
    char name[48];
    char time[24];
    char created_at[32];
    char text[512];
    bool edited;
    bool pinned;
    int reply_to_id;
    char reply_to_name[48];
    char reply_to_text[160];
    char attachments[192];
    int voice_ms;
    bool missed_call;
    int attachment_count;
    int attachment_ids[PENDING_ATTACHMENT_LIMIT];
    unsigned image_mask;
} ChatMessage;

typedef struct ChatChannel {
    int id;
    int guild_id;
    char guild_name[80];
    char name[48];
    char topic[160];
    char kind[16];
    char category[48];
    int position;
    int unread_count;
    int permissions;
    int peer_last_read_message_id;
    int peer_user_id;
    char peer_presence[16];
    char last_message_preview[160];
    char last_message_time[24];
    char last_message_sender[48];
    bool direct;
    bool voice;
    ChatMessage messages[MESSAGE_LIMIT];
    int message_count;
} ChatChannel;

typedef struct ChatGuild {
    int id;
    char name[80];
    char description[240];
    char icon_color[16];
    int member_count;
    int permissions;
    bool discoverable;
    bool owner;
} ChatGuild;

typedef struct FriendEntry {
    int request_id;
    int user_id;
    char name[48];
    char username[40];
    char presence[16];
} FriendEntry;

typedef struct FriendActionContext {
    int request_id;
    int user_id;
} FriendActionContext;

typedef struct BlockedEntry {
    int user_id;
    char name[48];
    char username[40];
} BlockedEntry;

typedef struct VoiceContext {
    int channel_index;
    int channel_id;
} VoiceContext;

typedef struct ChannelContext {
    int channel_index;
} ChannelContext;

typedef struct ActivityContext {
    int channel_index;
    char title[96];
    char detail[160];
    char time[24];
} ActivityContext;


typedef struct MessageActionContext {
    int channel_index;
    int message_index;
} MessageActionContext;

typedef enum ChatPage {
    CHAT_PAGE_ROOMS,
    CHAT_PAGE_DIRECT_MESSAGES,
    CHAT_PAGE_ACTIVITY,
    CHAT_PAGE_DISCOVER,
    CHAT_PAGE_SETTINGS,
    CHAT_PAGE_VOICE,
    CHAT_PAGE_CHATS,
    CHAT_PAGE_NONE = -1
} ChatPage;


typedef struct App {
    AromaWindow *window;
    AromaNode *root;
    AromaNode *channel_list;
    AromaNode *messages;
    AromaNode *composer;
    AromaNode *send_button;
    AromaNode *mic_button;
    AromaNode *header_prefix;
    AromaNode *header_title;
    AromaNode *header_topic;
    AromaNode *header_attach_button;
    AromaNode *section_label;
    AromaNode *search;
    AromaNode *status;
    AromaNode *xfer_bar;
    AromaNode *invite_sheet;
    AromaNode *channels_sheet;
    AromaNode *channels_sheet_rooms_btn;
    AromaNode *channels_sheet_dms_btn;
    AromaNode *actions_sheet;
    AromaNode *members_sheet;
    AromaNode *mobile_nav_bar;
    AromaNode *invite_button;
    AromaNode *create_room_submit_button;
    AromaNode *invite_dialog;
    AromaNode *invite_qr_canvas;
    AromaNode *invite_qr_url;
    AromaNode *invite_qr_url2;
    AromaNode *invite_qr_hint;
    int invite_qr_size;
    AromaNode *create_room_sheet;
    AromaNode *new_channel_sheet;
    AromaNode *new_channel_name;
    int new_channel_guild;
    AromaNode *create_room_name;
    AromaNode *create_room_topic;
    AromaNode *room_details_sheet;
    AromaNode *navigation_buttons[CHAT_PAGE_COUNT];
    AromaNode *activity_status;
    AromaNode *settings_presence;
    AromaNode *settings_notifications;
    AromaNode *settings_account;
    AromaNode *sidebar_account_name;
    AromaNode *sidebar_presence;
    AromaNode *sidebar_presence_dot;
    AromaNode *account_dialog;
    AromaNode *account_name;
    AromaNode *account_username;
    AromaNode *account_about;
    AromaNode *account_submit_button;
    AromaNode *terms_checkbox;
    AromaNode *auth_page;
    AromaNode *auth_title;
    AromaNode *auth_message;
    AromaNode *auth_status;
    AromaNode *auth_back_button;
    int auth_form_y;
    int auth_center_x;
    int auth_form_width;
    AromaNode *activity_list;
    AromaNode *voice_state;
    AromaNode *voice_rtc_label;
    AromaNode *voice_mic_button;
    AromaNode *voice_deaf_button;
    AromaNode *voice_earpiece_button;
    AromaNode *voice_camera_button;
    AromaNode *voice_content;
    AromaNode *voice_local_video;
    AromaNode *voice_remote_video;
    AromaNode *voice_peer_labels[AROMA_RTC_MAX_PEERS];
    int voice_peer_user_ids[AROMA_RTC_MAX_PEERS];
    AromaNode *voice_peer_glow[AROMA_RTC_MAX_PEERS][3];
    int voice_peer_label_count;
    AromaNode *typing_label;
    AromaNode *members_header;
    AromaNode *members_list;
    AromaNode *edit_sheet;
    AromaNode *edit_input;
    AromaNode *attach_sheet;
    AromaNode *attach_path;
    AromaNode *friends_sheet;
    AromaNode *friends_username;
    AromaNode *friends_list;
    AromaNode *friends_submit_button;
    AromaFont *headline_font;
    AromaFont *title_font;
    AromaFont *body_font;
    AromaFont *small_font;
    AromaFont *icon_font;
    AromaFont *logo_icon_font;
    int screen_width;
    int screen_height;
    bool mobile_layout;
    int nav_bar_height;
    int channel_list_width;
    int members_list_width;
    int rail_width;
    int header_height;
    int sidebar_width;
    int member_width;
    int chat_x;
    int chat_width;
    int chat_height;
    int composer_y;
    int dialog_form_width;
    int voice_content_width;
    int header_actions_x;
    int current_user_id;
    time_t backend_last_poll;
    time_t voice_last_poll;
    uint64_t voice_stats_last_ms;
    time_t typing_last_sent;
    time_t typing_banner_until;
    char typing_banner[96];
    ChatPage current_page;
    int captured_page;
    int page_node_counts[CHAT_PAGE_COUNT];
    AromaNode *page_nodes[CHAT_PAGE_COUNT][CHAT_PAGE_NODE_LIMIT];
    int presence;
    bool notifications_enabled;
    bool aec_enabled;
    bool ns_enabled;
    bool test_mode;
    bool backend_available;
    bool microphone_muted;
    bool deafened;
    bool earpiece_enabled;
    bool camera_enabled;
    bool in_voice;
    bool voice_has_remote_video;
    int voice_channel_id;
    char voice_channel_name[48];
    char voice_session_id[64];
    unsigned long long voice_last_signal_id;
    int voice_signal_count;
    uint64_t local_video_seq;
    uint64_t remote_video_seq;
    uint8_t *local_video_rgba;
    uint8_t *remote_video_rgba;
    AromaWebRtc *rtc;
    MediaIo *media_io;
    int edit_message_id;
    int edit_channel_index;
    int edit_message_index;
    int pending_attachment_ids[PENDING_ATTACHMENT_LIMIT];
    char pending_attachment_paths[PENDING_ATTACHMENT_LIMIT][512];
    int pending_attachment_count;
    AromaNode *attach_queue_strip;
    int guild_count;
    ChatGuild guilds[GUILD_LIMIT];
    int friend_count;
    FriendEntry friends[FRIEND_LIMIT];
    int blocked_count;
    BlockedEntry blocked[BLOCKED_LIMIT];
    int incoming_count;
    FriendEntry incoming[REQUEST_LIMIT];
    int outgoing_count;
    FriendEntry outgoing[REQUEST_LIMIT];
    FriendActionContext friend_accept_contexts[REQUEST_LIMIT];
    FriendActionContext friend_decline_contexts[REQUEST_LIMIT];
    FriendActionContext friend_message_contexts[FRIEND_LIMIT];
    FriendActionContext friend_remove_contexts[FRIEND_LIMIT];
    FriendActionContext friend_cancel_contexts[REQUEST_LIMIT];
    VoiceContext voice_contexts[CHANNEL_LIMIT];
    ChatChannel channels[CHANNEL_LIMIT];
    ChannelContext channel_contexts[CHANNEL_LIMIT];
    MessageActionContext edit_contexts[CHANNEL_LIMIT][MESSAGE_LIMIT];
    int channel_count;
    char account_display_name[48];
    int active_channel;
    bool direct_mode;
    int reply_target_id;
    int reply_target_channel;
    char reply_target_name[48];
    char reply_target_preview[160];
    AromaNode *reply_banner;
    AromaNode *reply_banner_text;
    AromaNode *reply_cancel_button;
    AromaNode *forward_dialog;
    AromaNode *forward_list;
    int forward_source_id;
    int forward_message_id;
    char message_search_query[96];
    bool message_search_mode;
    char invite_url[320];
    char invite_expires[32];
    int invite_url_channel;
    P2PClient backend;
} App;


extern App g;
extern int g_pending_voice_channel;
extern ActivityContext g_activity_contexts[CHANNEL_LIMIT];
extern int g_activity_count;
extern AromaWebRtc *g_rtc;
extern bool g_typing_in_channel[CHANNEL_LIMIT];
extern uint64_t g_typing_end_time;
extern bool g_message_read[CHANNEL_LIMIT][MESSAGE_LIMIT];
extern AromaNode *g_typing_label;

typedef struct ArmedDelete { int channel, id; uint64_t at; } ArmedDelete;
typedef struct SheetMessage { int channel, index, id; } SheetMessage;
typedef struct HistoryState {
    int channel_id;
    bool pinned;
    bool has_older, has_newer;
    int shift;
    int until_id;
    char until_at[32];
    int count, ids[MESSAGE_LIMIT], tops[MESSAGE_LIMIT];
} HistoryState;

extern ArmedDelete s_armed;
extern uint64_t s_nuclear_armed_at;
extern AromaNode *s_nuclear_button;
extern SheetMessage s_sheet_msg;
extern HistoryState s_history;

extern AromaNode *s_paint_root;
extern AromaNode *s_theme_buttons[];
extern AromaNode *s_theme_segments;

extern AromaNode *s_tor_main;
extern AromaNode *s_tor_friends;
extern AromaNode *s_tor_setup;
extern AromaNode *s_splash, *s_splash_art, *s_splash_note, *s_splash_skip;
extern AromaNode *s_splash_bar;
extern bool s_splash_on;
extern NatState s_tor_state;
extern int s_tor_percent;

extern bool s_locked;
extern AromaNode *s_lock;

extern AromaNode *s_spinner;
extern AromaNode *s_notifications_button;
extern AromaNode *s_clear_activity;
extern AromaNode *s_fp_status, *s_pin_status, *s_pin_button;
extern AromaNode *s_info_sheet, *s_message_sheet, *s_message_actions, *s_presence_sheet;
extern AromaNode *s_blocked_sheet, *s_report_sheet, *s_legal_sheet;
extern AromaNode *s_friend_qr_sheet;
extern AromaNode *s_friend_qr_canvas;
extern AromaNode *s_friend_qr_label;
extern AromaNode *s_friend_qr_label2;
extern AromaNode *s_friend_qr_hint;
extern AromaNode *s_friend_qr_button;
extern int s_friend_qr_size;
extern AromaNode *s_header_more_button;
extern AromaNode *s_header_info_button;
extern AromaNode *s_header_call_button;
extern AromaNode *s_rail_new_server, *s_list_new_server;
extern AromaNode *s_call_sheet;
extern AromaNode *s_request_sheet;
extern int s_request_id;
extern AromaNode *s_mention_buttons[3], *s_mention_banner;
extern char s_mention_names[3][48];
extern int s_mention_channel;
extern int s_call_channel;
extern AromaNode *s_refresh;
extern AromaNode *s_call_bar, *s_pins;
extern AromaNode *s_online_bar;
extern AromaNode *s_typing_bubble_label;
extern int s_chat_filter;
extern int s_list_top_offset;
extern bool s_collapsed[CHANNEL_LIMIT];

void aroma_button_set_text_scale(AromaNode *button_node, float scale);


void paint_label(AromaNode *n, uint32_t c);
void paint_card(AromaNode *n, uint32_t bg, uint32_t border);
void paint_button(AromaNode *n, uint32_t idle, uint32_t hover, uint32_t pressed, uint32_t text);
#ifndef APP_THEME_IMPL
#define aroma_label_set_color paint_label
#define aroma_card_set_colors paint_card
#define aroma_button_set_colors paint_button
#endif
void load_theme(void);
void apply_theme(void);
void refresh_theme_buttons(void);
bool on_theme_pick(AromaNode *node, void *user_data);
void on_theme_select(AromaNode *node, int index, void *user_data);

int clamp_int(int v, int lo, int hi);
int scaled_font_size(int size);
int dp(int value);
void set_status(const char *text);
void capture_root_node(AromaNode *parent, AromaNode *node);
void set_page_nodes_hidden(ChatPage page, bool hidden);
void set_font(AromaNode *label, AromaFont *font, uint32_t color);
AromaNode *add_label(AromaNode *parent, const char *text, int x, int y, AromaLabelStyle style, AromaFont *font, uint32_t color);
void add_bubble(AromaNode *row, int x, int y, int width, int height, uint32_t color, float radius);
AromaNode *add_card(AromaNode *parent, int x, int y, int width, int height, uint32_t color, float radius);
void set_button_font_keep_size(AromaNode *button, AromaFont *font);
void set_button_icon(AromaNode *button, const char *icon, const char *name);
void on_backend_busy(bool busy);
bool close_sheets(void);
void open_sheet(AromaNode *sheet);
int sheet_content_width(void);
AromaNode *make_sheet(const char *title, const char *message, int content_height, const char *dismiss);
void add_avatar(AromaNode *parent, const char *name, int x, int y, int size, int seed);
void make_scrollable(AromaNode *node);
void set_button_colors(AromaNode *node, uint32_t idle, uint32_t text);
void set_button_type(AromaNode *node, AromaButtonType type);
AromaNode *add_button(AromaNode *parent, const char *text, int x, int y, int width, int height, bool (*callback)(AromaNode *, void *), void *user_data, AromaButtonType type);
AromaNode *add_icon_button(AromaNode *parent, const char *icon, const char *name, int x, int y, int size, bool (*callback)(AromaNode *, void *), void *user_data, AromaButtonType type);
void add_centered(AromaNode *parent, int area_width, const char *text, int y, AromaLabelStyle style, AromaFont *font, uint32_t color);
void add_centered_button(AromaNode *parent, int area_width, const char *text, int y, int height, bool (*callback)(AromaNode *, void *), void *user_data, AromaButtonType type);
void add_empty_header(AromaNode *parent, int width, int y, const char *icon, const char *title, const char *body);
void add_friend_action(AromaNode *parent, int width, int y);
void show_empty_state(const char *icon, const char *title, const char *body, bool actions);
void show_list_empty_state(int list_w, bool searching);
void set_node_y(AromaNode *node, int y);
int font_width_dp(AromaFont *font, const char *text, float scale);
int font_line_height_dp(AromaFont *font);
void center_label_x(AromaNode *label, int center_x, AromaFont *font);
void add_page_heading(const char *title, const char *subtitle, int page);
bool text_is_blank(const char *text);
bool copy_to_clipboard(const char *text);
bool build_ui(void);
void destroy_fonts(void);

void update_tor_status(bool force);
void draw_qr_logo(uint8_t *rgba, int side, int symbol, int scale);
void splash_close(void);
bool splash_build(void);
void splash_hide_background(void);
void splash_tick(void);

void set_auth_status(const char *text, bool error);
void hide_auth_page(void);
void update_auth_back_button(void);
void show_auth_page(void);
bool on_account_submit(AromaNode *node, void *user_data);

bool allow_hit(AromaNode *node, int x, int y, void *user_data);
bool block_keys(AromaEvent *event, void *user_data);
void animate_chat(bool opening);
void on_mode_click(void *user_data);
bool on_open_channels_sheet(AromaNode *node, void *user_data);
bool on_open_actions_sheet(AromaNode *node, void *user_data);
void on_mobile_nav_selected(AromaNode *bar, int index, void *user_data);
bool on_rooms_clicked(AromaNode *node, void *user_data);
bool on_dms_clicked(AromaNode *node, void *user_data);
bool on_activity_clicked(AromaNode *node, void *user_data);
bool on_settings_clicked(AromaNode *node, void *user_data);
void on_filter_changed(AromaNode *node, int index, void *user_data);
void on_pull_refresh(void *user_data);
bool on_return_to_call(AromaNode *node, void *user_data);
bool on_info_clicked(AromaNode *node, void *user_data);
bool on_new_find_people(AromaNode *node, void *user_data);
bool on_back_to_chats(AromaNode *node, void *user_data);
void show_page(ChatPage page);
bool on_set_presence(AromaNode *node, void *user_data);
bool on_toggle_notifications(AromaNode *node, void *user_data);
bool on_nuclear_delete(AromaNode *node, void *user_data);
bool on_change_presence(AromaNode *node, void *user_data);
void populate_activity_list(void);
void build_activity_page(void);
void build_settings_page(void);
void notify_desktop(const char *title, const char *text);
bool on_app_back(void *user_data);
bool on_lock_app(AromaNode *node, void *user_data);

void viewer_poll(void);
bool viewer_key(uint32_t key);
bool viewer_open(int message_id, int attachment);

bool fp_enabled(void);
void fp_stop(void);
bool on_toggle_fingerprint(AromaNode *node, void *user_data);
void fp_poll(void);
void pin_path(char *out, size_t size);
void lock_key(char key);
void pin_poll(void);
void lock_show(void);
bool on_set_passcode(AromaNode *node, void *user_data);
bool passcode_handle_back(void);

int json_number(const cJSON *object, const char *name);
bool copy_json_text(char *output, size_t output_size, const cJSON *object, const char *name);
void show_backend_error(const char *action);
bool history_at_bottom(void);
bool backend_load_messages(int channel_index, bool *changed);
int find_channel_by_id(int id);
void on_mic_permission_result(const char *permission, bool granted);
bool android_prepare_microphone(int action, int channel_id);
void poll_mic_permission(void);
void on_android_document_picked(const char *path);
void poll_android_document(void);
int find_channel_by_name(const char *name, bool direct);
int find_channel_by_guild_and_name(int guild_id, const char *name);
bool backend_mark_read(int channel_index);
bool backend_load_channels(void);
bool backend_load_preferences(void);
bool backend_load_account(void);
bool backend_load_activity(void);
bool backend_load_workspace(void);
bool backend_update_preferences(void);
bool backend_load_friends(void);
bool backend_load_blocked(void);
void backend_poll_gateway_and_voice(void);
void backend_poll_active_room(void);
void page_history(void);

void update_typing_ui(void);
bool search_matches(const char *text, const char *query);
bool channel_matches(const ChatChannel *channel, const char *query);
void rebuild_channels(void);
void update_header(void);
void update_composer_placeholder(void);
void rebuild_members_panel(void);
void on_close_create_room(void *user_data);
bool on_room_details_clicked(AromaNode *node, void *user_data);
void fill_pins(void);
bool on_create_room_submit(AromaNode *node, void *user_data);
bool on_new_room_clicked(AromaNode *node, void *user_data);
bool on_new_channel_clicked(AromaNode *node, void *user_data);
bool on_create_channel_submit(AromaNode *node, void *user_data);
void on_new_room_clicked_fab(void *user_data);

bool on_edit_message_clicked(AromaNode *node, void *user_data);
bool on_delete_message_clicked(AromaNode *node, void *user_data);
bool on_pin_message_clicked(AromaNode *node, void *user_data);
bool is_own_message(const ChatMessage *message);
void clear_reply_target(void);
bool on_cancel_reply_clicked(AromaNode *node, void *user_data);
bool on_reply_inline_clicked(AromaNode *node, void *user_data);
void poll_forward(void);
bool on_forward_message_clicked(AromaNode *node, void *user_data);
bool on_more_actions_clicked(AromaNode *node, void *user_data);
void expire_delete_confirm(void);
void rebuild_messages(void);
void poll_message_downloads(void);
void on_close_edit(void *user_data);
bool on_save_edit_clicked(AromaNode *node, void *user_data);
bool on_edit_submit(AromaNode *node, const char *text, void *user_data);
void hide_mention_nodes(bool banner_too);
void update_mention_suggestions(const char *text);
bool on_mention_pick(AromaNode *node, void *user_data);
bool on_mention_open(AromaNode *node, void *user_data);

void poll_file(void);
bool on_file_clicked(AromaNode *node, void *user_data);
void forget_voice_nodes(void);
void stop_player(void);
bool on_voice_play(AromaNode *node, void *user_data);
void add_voice_player(AromaNode *parent, int x, int y, int width, int id, int ms, uint32_t color);
void poll_voice(void);
bool on_mic_clicked(AromaNode *node, void *user_data);
bool on_send_clicked(AromaNode *node, void *user_data);
bool on_composer_changed(AromaNode *node, const char *text, void *user_data);
bool on_submit(AromaNode *node, const char *text, void *user_data);
void on_close_attach(void *user_data);
bool on_attach_clicked(AromaNode *node, void *user_data);
bool on_gallery_clicked(AromaNode *node, void *user_data);
bool on_camera_clicked(AromaNode *node, void *user_data);
void rebuild_attach_queue(void);
bool on_attach_submit(AromaNode *node, const char *text, void *user_data);

void hide_invite_qr(void);
void show_qr_bitmap(AromaNode *view, const QrCode *qr);
bool on_invite_clicked(AromaNode *node, void *user_data);
bool on_copy_invite(AromaNode *node, void *user_data);
bool on_say_hi(AromaNode *node, void *user_data);
bool on_join_call(AromaNode *node, void *user_data);
bool on_unfriend_chat(AromaNode *node, void *user_data);
void on_unfriend_action(void *user_data);
bool refresh_friends(void);
bool on_request_answer(AromaNode *node, void *user_data);
bool on_friend_remove(AromaNode *node, void *user_data);
bool on_friend_message(AromaNode *node, void *user_data);
bool friend_block_user(int user_id, const char *name, const char *username, const char *peer_id);
bool friend_unblock_user(int user_id);
void open_blocked_users_sheet(void);
void rebuild_blocked_users_list(void);
void open_privacy_policy_sheet(void);
void open_community_guidelines_sheet(void);
bool legal_terms_read(void);
void legal_reset_terms_read(void);
void legal_tick(void);
void open_child_safety_sheet(void);
bool on_open_privacy_policy(AromaNode *node, void *user_data);
bool on_open_community_guidelines(AromaNode *node, void *user_data);
bool on_open_child_safety(AromaNode *node, void *user_data);
bool on_open_support(AromaNode *node, void *user_data);
void open_report_sheet(const char *reported_name, int reported_user_id,
                       int channel_id, int message_id);
bool on_copy_friend_code(AromaNode *node, void *user_data);
bool on_paste_friend_code(AromaNode *node, void *user_data);
void poll_qr_scan(void);
void on_qr_photo(const char *path);
void poll_qr_photo(void);
bool on_scan_friend_qr(AromaNode *node, void *user_data);
bool on_friend_my_qr_clicked(AromaNode *node, void *user_data);
bool on_friend_request_add(AromaNode *node, void *user_data);
bool on_friend_username_submit(AromaNode *node, const char *text, void *user_data);
void rebuild_friends_list(void);
bool on_friends_clicked(AromaNode *node, void *user_data);

bool backend_join_voice(int channel_index);
bool backend_leave_voice(void);
bool backend_update_voice_state(void);
uint64_t monotonic_ms(void);
void pump_voice_video_frames(void);
bool on_call_clicked(AromaNode *node, void *user_data);
void return_to_conversation(void);
void update_voice_controls(void);
void update_voice_live_metrics(void);
bool on_toggle_microphone(AromaNode *node, void *user_data);
bool on_toggle_deafen(AromaNode *node, void *user_data);
bool on_toggle_earpiece(AromaNode *node, void *user_data);
bool on_toggle_camera(AromaNode *node, void *user_data);
bool on_leave_voice(AromaNode *node, void *user_data);
bool finish_voice_join(int channel_index);
void populate_voice_page(void);
void build_voice_page(void);

bool passcode_handle_back(void);
bool viewer_is_open(void);
void viewer_close(void);
bool viewer_build(void);
bool lock_build(void);
void qr_scan_join(void);
void save_file(const char *path);
bool on_upload_clicked(AromaNode *node, void *user_data);
bool on_clear_attachments_clicked(AromaNode *node, void *user_data);
bool on_category_clicked(AromaNode *node, void *user_data);
bool on_channel_selected(AromaNode *node, void *user_data);
bool on_search_changed(AromaNode *node, const char *text, void *user_data);
bool on_search_submit(AromaNode *node, const char *text, void *user_data);
void on_channels_sheet_new_room(void *user_data);
void on_channels_sheet_done(void *user_data);
void on_actions_sheet_done(void *user_data);
bool on_info_action(AromaNode *node, void *user_data);
bool on_action_sheet_attach(AromaNode *node, void *user_data);
bool on_action_sheet_gallery(AromaNode *node, void *user_data);
bool on_action_sheet_camera(AromaNode *node, void *user_data);
bool on_action_sheet_invite(AromaNode *node, void *user_data);
bool on_action_sheet_members(AromaNode *node, void *user_data);
bool on_action_sheet_voice(AromaNode *node, void *user_data);
void on_members_sheet_done(void *user_data);
void open_activity_channel(int channel_index);
void on_sheet_done(void *user_data);
bool on_call_back(AromaNode *node, void *user_data);
AromaNode *setup_node(int step, AromaNode *node);
AromaNode *add_auth_text(AromaNode *parent, const char *text, int x, int y,
                         AromaLabelStyle style, AromaFont *font, uint32_t color);
void set_setup_step(int step);
bool on_setup_step(AromaNode *node, void *user_data);
bool on_setup_name_changed(AromaNode *node, const char *text, void *user_data);
bool on_auth_field_submit(AromaNode *node, const char *text, void *user_data);
void enter_test_mode(void);
extern AromaNode *s_wipe;
extern AromaNode *s_setup_nodes[3][32];
extern int s_setup_count[3];
extern int s_setup_step_index;
extern AromaNode *s_setup_initial;
extern char s_friend_code[1024];
bool on_voice_join_clicked(AromaNode *node, void *user_data);
int wrap_message(const char *text, char lines[][96], int capacity, int max_width);

#endif