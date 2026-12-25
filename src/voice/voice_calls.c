#include "app_state.h"

static int s_vid_uid[8], s_vid_count;
static AromaNode *s_vid_node[8];

 bool backend_join_voice(int channel_index)
{
    if (!g.backend.ready || channel_index < 0 ||
        channel_index >= g.channel_count)
        return false;
    ChatChannel *channel = &g.channels[channel_index];
    if (channel->id < 1)
        return false;

    if (!g.rtc || !g.media_io) {
        snprintf(g.backend.error, sizeof(g.backend.error), "%s",
                 "Voice calls are not available in this build");
        return false;
    }

    if (g.in_voice && g.voice_channel_id != channel->id)
        (void)backend_leave_voice();
    char path[96];
    snprintf(path, sizeof(path), "/api/channels/%d/voice/join", channel->id);
    cJSON *result = p2p_request(&g.backend, "POST", path, NULL);
    if (!result)
        return false;
    const cJSON *session =
        cJSON_GetObjectItemCaseSensitive(result, "sessionId");
    const cJSON *latest =
        cJSON_GetObjectItemCaseSensitive(result, "latestSignalId");
    const cJSON *participants =
        cJSON_GetObjectItemCaseSensitive(result, "participants");
    const cJSON *ice_servers =
        cJSON_GetObjectItemCaseSensitive(result, "iceServers");
    g.in_voice = true;
    g.voice_channel_id = channel->id;
    snprintf(g.voice_channel_name, sizeof(g.voice_channel_name), "%s",
             channel->name);
    if (cJSON_IsString(session))
        snprintf(g.voice_session_id, sizeof(g.voice_session_id), "%s",
                 session->valuestring);
    else
        g.voice_session_id[0] = '\0';
    g.voice_last_signal_id =
        cJSON_IsNumber(latest) && latest->valuedouble > 0
            ? (unsigned long long)latest->valuedouble
            : 0;
    g.voice_last_poll = 0;
    g.voice_signal_count = 0;
    g.microphone_muted = false;
    g.deafened = false;
    g.earpiece_enabled = false;
    android_audio_clear_route();
    g.camera_enabled = false;
    g.voice_has_remote_video = false;
    g.local_video_seq = 0;
    g.remote_video_seq = 0;
    s_vid_count = 0;

    char *parts_json =
        participants ? cJSON_PrintUnformatted(participants) : NULL;
    char *ice_json =
        ice_servers ? cJSON_PrintUnformatted(ice_servers) : NULL;
    bool joined = aroma_webrtc_join_voice(g.rtc, channel->id,
                                          parts_json ? parts_json : "[]",
                                          ice_json ? ice_json : "[]",
                                          g.voice_last_signal_id);
    free(parts_json);
    free(ice_json);
    cJSON_Delete(result);

    if (!joined) {
        (void)backend_leave_voice();
        snprintf(g.backend.error, sizeof(g.backend.error), "%s",
                 "The call engine could not start");
        return false;
    }
    media_io_start(g.media_io);
    return true;
}

 bool backend_leave_voice(void)
{
    if (!g.backend.ready || !g.in_voice)
        return false;
    if (g.media_io)
        media_io_stop(g.media_io);
    if (g.rtc)
        aroma_webrtc_leave_voice(g.rtc);
    if (g.voice_channel_id > 0)
        p2p_decline_call(g.voice_channel_id);
    char path[96];
    snprintf(path, sizeof(path), "/api/channels/%d/voice/leave",
             g.voice_channel_id);
    cJSON *result = p2p_request(&g.backend, "POST", path, NULL);
    if (result)
        cJSON_Delete(result);
    g.in_voice = false;
    g.voice_channel_id = 0;
    g.voice_channel_name[0] = '\0';
    g.voice_session_id[0] = '\0';
    g.voice_last_signal_id = 0;
    g.voice_signal_count = 0;
    g.microphone_muted = false;
    g.deafened = false;
    g.earpiece_enabled = false;
    android_audio_clear_route();
    g.camera_enabled = false;
    g.voice_has_remote_video = false;
    g.voice_local_video = NULL;
    g.voice_remote_video = NULL;
    g.local_video_seq = 0;
    g.remote_video_seq = 0;
    return result != NULL;
}

 bool backend_update_voice_state(void)
{
    if (!g.backend.ready || !g.in_voice)
        return true;
    cJSON *body = cJSON_CreateObject();
    if (!body)
        return false;
    cJSON_AddBoolToObject(body, "selfMute", g.microphone_muted);
    cJSON_AddBoolToObject(body, "selfDeaf", g.deafened);
    cJSON_AddBoolToObject(body, "video", g.camera_enabled);
    cJSON *result =
        p2p_request(&g.backend, "PATCH", "/api/voice/state", body);
    cJSON_Delete(body);
    if (!result)
        return false;
    cJSON_Delete(result);
    return true;
}

 uint64_t monotonic_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

 void pump_voice_video_frames(void)
{
    if (!g.media_io || !g.in_voice || g.current_page != CHAT_PAGE_VOICE)
        return;
    const int max_bytes = 640 * 480 * 4;
    if (!g.local_video_rgba)
        g.local_video_rgba = malloc((size_t)max_bytes);
    if (!g.remote_video_rgba)
        g.remote_video_rgba = malloc((size_t)max_bytes);

    if (g.local_video_rgba && g.voice_local_video) {
        int w = 0, h = 0;
        if (media_io_take_local_video_frame(g.media_io, &g.local_video_seq,
                                            g.local_video_rgba, max_bytes,
                                            &w, &h)) {
            aroma_video_push_frame(g.voice_local_video, g.local_video_rgba, w,
                                   h);
        }
    }
    for (int n = 0; g.remote_video_rgba && n < 8; ++n) {
        int uid = 0, w = 0, h = 0, k = 0;
        if (!media_io_take_remote_video_frame(g.media_io, &g.remote_video_seq,
                                              &uid, g.remote_video_rgba,
                                              max_bytes, &w, &h))
            break;
        while (k < s_vid_count && s_vid_uid[k] != uid)
            ++k;
        if (k == s_vid_count) {
            if (k == 8)
                continue;
            s_vid_uid[s_vid_count++] = uid;
            populate_voice_page();
        }
        if (s_vid_node[k])
            aroma_video_push_frame(s_vid_node[k], g.remote_video_rgba, w, h);
    }
}


 bool on_call_back(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    return on_call_clicked(NULL, NULL);
}


 bool on_call_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    int target = -1;
    if (!g.in_voice && g.active_channel >= 0 &&
        g.active_channel < g.channel_count) {
        ChatChannel *active = &g.channels[g.active_channel];
        if (active->direct || active->voice)
            target = g.active_channel;
        for (int i = 0; target < 0 && i < g.channel_count; ++i)
            if (g.channels[i].voice && g.channels[i].guild_id == active->guild_id)
                target = i;
    }
    if (!g.in_voice && target < 0) {
        set_status("No voice room here");
        return true;
    }
    show_page(CHAT_PAGE_VOICE);
    populate_voice_page();
    if (target < 0)
        return true;
    VoiceContext context = {0};
    context.channel_index = target;
    context.channel_id = g.channels[target].id;
    return on_voice_join_clicked(NULL, &context);
}


 void return_to_conversation(void)
{
    if (g.active_channel >= 0 && g.active_channel < g.channel_count &&
        g.channels[g.active_channel].voice)
        for (int i = 0; i < g.channel_count; ++i)
            if (!g.channels[i].voice && !g.channels[i].direct &&
                g.channels[i].guild_id == g.channels[g.active_channel].guild_id) {
                g.active_channel = i;
                g.direct_mode = false;
                break;
            }
    update_header();
    rebuild_channels();
    rebuild_messages();
    show_page(g.direct_mode ? CHAT_PAGE_DIRECT_MESSAGES : CHAT_PAGE_ROOMS);
}


 void update_voice_controls(void)
{
    if (g.voice_state) {
        char status[128];
        snprintf(status, sizeof(status),
                 "Mic %s · Audio %s",
                 g.microphone_muted ? "muted" : "ready",
                 g.deafened ? "deafened" : "live");
        aroma_label_set_text(g.voice_state, status);
    }
    if (g.voice_mic_button) {
        set_button_font_keep_size(g.voice_mic_button, g.icon_font);
        aroma_button_set_label(g.voice_mic_button,
                               g.microphone_muted ? AROMA_ICON_MIC_OFF : AROMA_ICON_MIC);
    }
    if (g.voice_deaf_button) {
        set_button_font_keep_size(g.voice_deaf_button, g.icon_font);
        aroma_button_set_label(g.voice_deaf_button,
                               g.deafened ? AROMA_ICON_HEADSET_OFF : AROMA_ICON_HEADSET);
    }
    if (g.voice_earpiece_button) {
        set_button_font_keep_size(g.voice_earpiece_button, g.icon_font);
        aroma_button_set_label(g.voice_earpiece_button,
                               g.earpiece_enabled ? AROMA_ICON_PHONE_IN_TALK
                                                  : AROMA_ICON_VOLUME_UP);
    }
    if (g.voice_camera_button) {
        set_button_font_keep_size(g.voice_camera_button, g.icon_font);
        aroma_button_set_label(g.voice_camera_button,
                               g.camera_enabled ? AROMA_ICON_VIDEOCAM : AROMA_ICON_VIDEOCAM_OFF);
    }
}

static const char *rtc_state_label(int state)
{
    switch (state) {
    case 1:
        return "Connected";
    case 2:
        return "Reconnecting";
    case 3:
        return "Closed";
    default:
        return "Connecting";
    }
}

 void update_voice_live_metrics(void)
{
    if (!g.in_voice || g.current_page != CHAT_PAGE_VOICE)
        return;
    AromaRtcStats stats = {0};
    if (g.rtc)
        (void)aroma_webrtc_get_stats(g.rtc, &stats);

    if (g.voice_rtc_label) {
        char buf[160];
        int local_lvl = g.media_io ? media_io_get_local_audio_level(g.media_io) : 0;
        snprintf(buf, sizeof(buf),
                 "Tor voice: %d/%d connected · Mic %d%%%s · sent %llu · received %llu",
                 stats.connected_peers, stats.peer_count, local_lvl,
                 g.media_io && !media_io_has_audio_device(g.media_io)
                     ? " (no microphone)" : "",
                 (unsigned long long)stats.audio_tx_packets,
                 (unsigned long long)stats.audio_rx_packets);
        aroma_label_set_text(g.voice_rtc_label, buf);
    }

    for (int i = 0; i < g.voice_peer_label_count; ++i) {
        AromaNode *lbl = g.voice_peer_labels[i];
        int uid = g.voice_peer_user_ids[i];
        if (!lbl || uid < 1)
            continue;
        char state[128] = "";
        bool speaking = false;
        if (uid == g.current_user_id) {
            int lvl = g.media_io ? media_io_get_local_audio_level(g.media_io) : 0;
            snprintf(state, sizeof(state), "%s%s%s",
                     g.microphone_muted ? "Muted" : "Mic on",
                     g.deafened ? " · Deaf" : "",
                     g.camera_enabled ? " · Cam" : "");
        } else {
            const AromaRtcPeerStats *found = NULL;
            for (int p = 0; p < stats.peer_count && p < AROMA_RTC_MAX_PEERS; ++p) {
                if (stats.peers[p].user_id == uid) {
                    found = &stats.peers[p];
                    break;
                }
            }
            int lvl = g.media_io ? media_io_get_peer_audio_level(g.media_io, uid) : 0;
            speaking = found && !found->self_mute && lvl > 8;
            if (found) {
                snprintf(state, sizeof(state), "%s · %s%s",
                         rtc_state_label(found->conn_state),
                         found->self_mute ? "Muted" : "Live",
                         found->has_video || found->video_enabled ? " · Cam" : "");
            } else {
                snprintf(state, sizeof(state), "Signaling");
            }
        }
        aroma_label_set_text(lbl, state);
        for (int r = 0; r < 3; ++r)
            if (g.voice_peer_glow[i][r])
                aroma_node_set_hidden(g.voice_peer_glow[i][r], !speaking);
    }
    aroma_ui_request_redraw(NULL);
}


 bool on_toggle_microphone(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    bool previous = g.microphone_muted;
    g.microphone_muted = !g.microphone_muted;
    if (g.media_io)
        media_io_set_muted(g.media_io, g.microphone_muted);
    if (g.backend.ready && g.in_voice && !backend_update_voice_state()) {
        g.microphone_muted = previous;
        if (g.media_io)
            media_io_set_muted(g.media_io, g.microphone_muted);
        show_backend_error("Microphone state was not saved");
        return true;
    }
    if (g.backend.ready) {
        update_voice_controls();
        update_voice_live_metrics();
        set_status(g.microphone_muted ? "Microphone muted" : "Microphone live");
    } else {
        update_voice_controls();
        set_status("Voice preview updated locally");
    }
    return true;
}

 bool on_toggle_deafen(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    bool previous = g.deafened;
    g.deafened = !g.deafened;
    if (g.media_io)
        media_io_set_deafened(g.media_io, g.deafened);
    if (g.backend.ready && g.in_voice && !backend_update_voice_state()) {
        g.deafened = previous;
        if (g.media_io)
            media_io_set_deafened(g.media_io, g.deafened);
        show_backend_error("Audio state was not saved");
        return true;
    }
    update_voice_controls();
    update_voice_live_metrics();
    set_status(g.deafened ? "Remote audio muted" : "Remote audio enabled");
    return true;
}

bool on_toggle_earpiece(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    g.earpiece_enabled = !g.earpiece_enabled;
    android_audio_set_earpiece(g.earpiece_enabled);
    update_voice_controls();
    set_status(g.earpiece_enabled ? "Audio routed to earpiece"
                                  : "Audio routed to speaker");
    return true;
}

#if 0
 bool on_toggle_camera(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    bool previous = g.camera_enabled;
    g.camera_enabled = !g.camera_enabled;
    if (g.media_io && g.in_voice) {
        if (!media_io_set_camera_enabled(g.media_io, g.camera_enabled)) {
            g.camera_enabled = previous;
            set_status("Camera capture unavailable");
            return true;
        }
    }
    if (g.backend.ready && g.in_voice && !backend_update_voice_state()) {
        g.camera_enabled = previous;
        if (g.media_io)
            (void)media_io_set_camera_enabled(g.media_io, g.camera_enabled);
        show_backend_error("Camera state was not saved");
        return true;
    }
    if (g.backend.ready) {
        populate_voice_page();
        update_voice_controls();
        set_status(g.camera_enabled ? "Camera live" : "Camera stopped");
    } else {
        update_voice_controls();
        set_status("Voice preview updated locally");
    }
    return true;
}
#endif

 bool on_leave_voice(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (!g.backend.ready) {
        set_status("Voice preview closed");
        show_page(g.direct_mode ? CHAT_PAGE_DIRECT_MESSAGES : CHAT_PAGE_ROOMS);
        return true;
    }
    if (!g.in_voice) {
        set_status("Not connected to voice");
        return true;
    }
    if (!backend_leave_voice()) {
        show_backend_error("Could not leave voice");
        return true;
    }
    return_to_conversation();
    set_status("Left voice channel");
    return true;
}

 bool finish_voice_join(int channel_index)
{
    if (channel_index < 0 || channel_index >= g.channel_count) {
        set_status("That voice room is no longer available.");
        return true;
    }
    if (!backend_join_voice(channel_index)) {
        show_backend_error("Could not join voice");
        populate_voice_page();
        update_voice_controls();
        return true;
    }
    populate_voice_page();
    update_voice_controls();
    char status[96];
    snprintf(status, sizeof(status), "Joined voice · %s",
             g.channels[channel_index].name);
    set_status(status);
    return true;
}


bool on_voice_join_clicked(AromaNode *node, void *user_data)
{
    (void)node;
    VoiceContext *context = user_data;
    if (!context || !g.backend.ready)
        return true;
    int channel_index = context->channel_index;
    if (channel_index < 0 || channel_index >= g.channel_count ||
        g.channels[channel_index].id != context->channel_id)
        channel_index = find_channel_by_id(context->channel_id);
    if (channel_index < 0) {
        set_status("That voice room is no longer available.");
        return true;
    }
#ifdef __ANDROID__
    if (!android_prepare_microphone(MIC_ACTION_JOIN_CALL,
                                    g.channels[channel_index].id))
        return true;
#endif
    return finish_voice_join(channel_index);
}


static void populate_call_screen(int width)
{
    int w = width - 8;
    int h = g.screen_height - g.nav_bar_height - 84;
    if (h < 320)
        h = 320;
    add_card(g.voice_content, 4, 4, w, h, COLOR_SURFACE, 28.0f);

    char path[96];
    snprintf(path, sizeof(path), "/api/channels/%d/voice/participants",
             g.voice_channel_id);
    cJSON *root = p2p_request(&g.backend, "GET", path, NULL);
    const cJSON *list =
        root ? cJSON_GetObjectItemCaseSensitive(root, "participants") : NULL;
    const cJSON *others[8];
    int count = 0;
    const cJSON *p = NULL;
    if (cJSON_IsArray(list)) {
        char *json = cJSON_PrintUnformatted(list);
        if (json && g.rtc)
            aroma_webrtc_sync_participants(g.rtc, json);
        free(json);
        cJSON_ArrayForEach(p, list)
            if (count < 8 && json_number(p, "userId") != g.current_user_id)
                others[count++] = p;
    }

    char title[128];
    snprintf(title, sizeof(title), "%.80s", g.voice_channel_name);
    add_label(g.voice_content, title, 24, 18, LABEL_STYLE_LABEL_MEDIUM,
              g.body_font, COLOR_TEXT);
    if (count)
        snprintf(title, sizeof(title), "%d in call", count + 1);
    else
        snprintf(title, sizeof(title), "Waiting for others...");
    add_label(g.voice_content, title, 24, 38, LABEL_STYLE_LABEL_SMALL,
              g.small_font, COLOR_PRIMARY);

    memset(s_vid_node, 0, sizeof(s_vid_node));
    static const uint32_t tints[] = {0xFF1F3A5F, 0xFF4A2D5C, 0xFF1F4D3A,
                                     0xFF5C3A24};
    int cols = count > 2 ? 2 : 1;
    int rows = count ? (count + cols - 1) / cols : 1;
    int tw = (w - 16) / cols, th = (h - 150) / rows;
    for (int i = 0; i < count; ++i) {
        int uid = json_number(others[i], "userId");
        const cJSON *user =
            cJSON_GetObjectItemCaseSensitive(others[i], "user");
        const cJSON *name =
            cJSON_GetObjectItemCaseSensitive(user, "displayName");
        const char *who = cJSON_IsString(name) ? name->valuestring : "Guest";
        int tx = 12 + (i % cols) * tw, ty = 60 + (i / cols) * th;

        static const uint32_t glow_colors[3] = {0x33FF3B30, 0x77FF3B30,
                                                0xFFFF3B30};
        AromaNode *glow[3];
        for (int r = 0; r < 3; ++r) {
            int e = 6 - 2 * r;
            glow[r] = add_card(g.voice_content, tx - e, ty - e, tw - 6 + 2 * e,
                               th - 6 + 2 * e, glow_colors[r], 20.0f + e);
            if (glow[r])
                aroma_node_set_hidden(glow[r], true);
        }
        add_card(g.voice_content, tx, ty, tw - 6, th - 6,
                 tints[(unsigned)uid % 4], 16.0f);
        int k = 0;
        while (k < s_vid_count && s_vid_uid[k] != uid)
            ++k;
        if (k < s_vid_count && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(
                                   others[i], "video"))) {
            s_vid_node[k] = aroma_video_create(g.voice_content, NULL, tx, ty,
                                               tw - 6, th - 30);
            if (s_vid_node[k]) {
                aroma_video_set_show_controls(s_vid_node[k], false);
                aroma_video_set_corner_radius(s_vid_node[k], 16.0f);
                aroma_video_set_scale_mode(s_vid_node[k],
                                           AROMA_IMAGE_SCALE_COVER);
            }
        } else {
            char initial[5] = {0};
            size_t n = who[0] ? 1 : 0;
            while (n && n < 4 && ((unsigned char)who[n] & 0xC0) == 0x80)
                ++n;
            memcpy(initial, who, n);
            add_label(g.voice_content, initial, tx + tw / 2 - 10,
                      ty + th / 2 - 22, LABEL_STYLE_LABEL_MEDIUM, g.body_font,
                      COLOR_TEXT);
        }
        snprintf(title, sizeof(title), "%.40s%s", who,
                 cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(others[i],
                                                               "selfMute"))
                     ? " · muted" : "");
        add_label(g.voice_content, title, tx + 10, ty + th - 26,
                  LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_TEXT);
        AromaNode *live = add_label(g.voice_content, "", tx + 10, ty + 8,
                                    LABEL_STYLE_LABEL_SMALL, g.small_font,
                                    COLOR_PRIMARY);
        if (live && g.voice_peer_label_count < AROMA_RTC_MAX_PEERS) {
            g.voice_peer_labels[g.voice_peer_label_count] = live;
            memcpy(g.voice_peer_glow[g.voice_peer_label_count], glow,
                   sizeof(glow));
            g.voice_peer_user_ids[g.voice_peer_label_count++] = uid;
        }
    }
    cJSON_Delete(root);

    g.voice_state = add_label(g.voice_content, "", 24, h - 80,
                              LABEL_STYLE_LABEL_SMALL, g.small_font,
                              COLOR_MUTED);
    int btn_count = 3;
#ifdef __ANDROID__
    btn_count = 4;
#endif
    int bw = (w - 24) / btn_count;
    if (bw > 96)
        bw = 96;
    int bx = 4 + (w - btn_count * bw) / 2, by = h - 60;
    g.voice_mic_button = add_button(
        g.voice_content, g.microphone_muted ? "Unmute" : "Mute", bx + 3, by,
        bw - 6, 48, on_toggle_microphone, NULL, BUTTON_TYPE_TONAL);
    g.voice_deaf_button = add_button(
        g.voice_content, g.deafened ? "Undeafen" : "Deafen",
        bx + bw + 3, by, bw - 6, 48, on_toggle_deafen, NULL,
        BUTTON_TYPE_TONAL);
#ifdef __ANDROID__
    g.voice_earpiece_button = add_button(
        g.voice_content, g.earpiece_enabled ? "Speaker" : "Earpiece",
        bx + 2 * bw + 3, by, bw - 6, 48, on_toggle_earpiece, NULL,
        BUTTON_TYPE_TONAL);
    AromaNode *end = add_button(g.voice_content, "End", bx + 3 * bw + 3, by,
                                bw - 6, 48, on_leave_voice, NULL,
                                BUTTON_TYPE_FILLED);
#else
    g.voice_earpiece_button = NULL;
    AromaNode *end = add_button(g.voice_content, "End", bx + 2 * bw + 3, by,
                                bw - 6, 48, on_leave_voice, NULL,
                                BUTTON_TYPE_FILLED);
#endif
    set_button_icon(end, AROMA_ICON_CALL_END, "Leave call");
    if (end)
        set_button_colors(end, COLOR_ERROR, COLOR_ON_ERROR);

    aroma_container_set_content_size(g.voice_content, dp(width), dp(h + 8));
    aroma_container_set_scroll(g.voice_content, 0, 0);
    update_voice_controls();
    update_voice_live_metrics();
}

#if 0
static void populate_call_list(int width)
{
    int rows = 0;
    for (int i = 0; i < g.channel_count && rows < 16; ++i) {
        ChatChannel *c = &g.channels[i];
        if ((!c->voice && !c->direct) || c->id < 1)
            continue;
        int y = rows++ * 72;
        add_avatar(g.voice_content, c->name, 4, y + 16, 40, c->id);
        add_label(g.voice_content, c->name, 60, y + 17,
                  LABEL_STYLE_LABEL_MEDIUM, g.body_font, COLOR_TEXT);
        add_label(g.voice_content, c->direct ? "Direct call" : "Voice room",
                  60, y + 41, LABEL_STYLE_LABEL_SMALL, g.small_font,
                  COLOR_MUTED);
        g.voice_contexts[i].channel_index = i;
        g.voice_contexts[i].channel_id = c->id;
        AromaNode *call = add_icon_button(
            g.voice_content, AROMA_ICON_CALL,
            c->direct ? "Call" : "Join voice room", width - 56, y + 12, 48,
            on_voice_join_clicked, &g.voice_contexts[i], BUTTON_TYPE_TONAL);
        AromaButton *round = call ? AROMA_NODE_AS(call, AromaButton) : NULL;
        if (round)
            round->corner_radius = (float)dp(24);
        add_card(g.voice_content, 60, y + 71, width - 68, 1, COLOR_LINE, 0);
    }
    if (!rows) {
        add_label(g.voice_content, "No calls yet", 16, 48,
                  LABEL_STYLE_LABEL_LARGE, g.title_font, COLOR_TEXT);
        add_label(g.voice_content, "Start a chat, then call from here.", 16,
                  80, LABEL_STYLE_LABEL_SMALL, g.body_font, COLOR_MUTED);
    }
    aroma_container_set_content_size(g.voice_content, dp(width),
                                     dp(rows ? rows * 72 + 8 : 140));
    aroma_container_set_scroll(g.voice_content, 0, 0);
}
#endif

static void populate_voice_page_content(void)
{
    if (!g.voice_content)
        return;
    g.voice_state = NULL;
    g.voice_rtc_label = NULL;
    g.voice_mic_button = NULL;
    g.voice_deaf_button = NULL;
    g.voice_camera_button = NULL;
    g.voice_local_video = NULL;
    g.voice_remote_video = NULL;
    g.voice_peer_label_count = 0;
    memset(g.voice_peer_labels, 0, sizeof(g.voice_peer_labels));
    memset(g.voice_peer_glow, 0, sizeof(g.voice_peer_glow));
    memset(g.voice_peer_user_ids, 0, sizeof(g.voice_peer_user_ids));
    aroma_node_remove_all_children(g.voice_content);

    int width = g.voice_content_width;
    if (width < 220)
        width = 220;
    int x = 4;
    int y = 4;
    int card_width = width - 12;
    if (card_width > 640)
        card_width = 640;
    bool local_preview = !g.backend.ready;
    bool connected = g.backend.ready && g.in_voice;
    if (connected) {
        populate_call_screen(width);
        return;
    }
    if (g.backend.ready) {
        add_label(g.voice_content, "Not in a call", 24, 24,
                  LABEL_STYLE_LABEL_MEDIUM, g.body_font, COLOR_MUTED);
        return;
    }

    char detail[240];
    if (local_preview) {
        snprintf(detail, sizeof(detail),
                 "Connect to the community backend for voice chat over Tor.");
    } else if (connected) {
        bool has_mic = g.media_io ? media_io_has_audio_device(g.media_io) : false;
        snprintf(detail, sizeof(detail),
                 "Connected to ~%s · Opus audio over Tor%s.",
                 g.voice_channel_name,
                 has_mic ? "" : " (listen-only: no mic)");
    } else {
        snprintf(detail, sizeof(detail),
                 "Pick a room or chat below to start a call.");
    }

    char detail_lines[3][96];
    int detail_count =
        wrap_message(detail, detail_lines, 2, card_width - 28);
    int base_h = 32 + detail_count * 16 + 8;
    bool show_controls = local_preview || connected;
    int controls_extra = connected ? 92 : (show_controls ? 70 : 4);
    int card_height = base_h + controls_extra;
    add_card(g.voice_content, x, y, card_width, card_height, COLOR_SURFACE,
             10.0f);
    const char *heading =
        local_preview ? "Voice preview" : connected ? "Connected · Tor" : "Not connected";
    add_label(g.voice_content, heading, x + 14, y + 10,
              LABEL_STYLE_LABEL_MEDIUM, g.body_font,
              connected ? COLOR_GREEN : COLOR_TEXT);
    for (int line = 0; line < detail_count; ++line)
        add_label(g.voice_content, detail_lines[line], x + 14,
                  y + 32 + line * 16, LABEL_STYLE_LABEL_SMALL, g.small_font,
                  COLOR_MUTED);
    if (show_controls) {
        int state_y = y + base_h;
        int rtc_y = state_y + (connected ? 18 : 0);
        int controls_y = rtc_y + 20;
        g.voice_state = add_label(g.voice_content,
                                  "Mic ready · Audio live · Camera off",
                                  x + 14, state_y, LABEL_STYLE_LABEL_SMALL,
                                  g.small_font, COLOR_MUTED);
        if (connected) {
            g.voice_rtc_label = add_label(
                g.voice_content, "Tor voice: connecting…", x + 14, rtc_y,
                LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_PRIMARY);
        }
        int bx = x + 14;
        g.voice_mic_button = add_button(
            g.voice_content, g.microphone_muted ? "Unmute" : "Mute",
            bx, controls_y, 74, 44, on_toggle_microphone, NULL,
            BUTTON_TYPE_OUTLINED);
        bx += 80;
        if (connected) {
            g.voice_deaf_button = add_button(
                g.voice_content, g.deafened ? "Undeafen" : "Deafen",
                bx, controls_y, 84, 44, on_toggle_deafen, NULL,
                BUTTON_TYPE_OUTLINED);
            bx += 90;
        }
        if (connected)
            set_button_icon(
                add_button(g.voice_content, "Leave", bx, controls_y, 70, 44,
                           on_leave_voice, NULL, BUTTON_TYPE_FILLED),
                AROMA_ICON_CALL_END, "Leave call");
    }
    y += card_height + 10;

    if (connected && (g.camera_enabled || g.voice_has_remote_video)) {
        add_label(g.voice_content, "Video streams", x + 4, y,
                  LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
        y += 20;
        int tile_w = (g.camera_enabled && g.voice_has_remote_video)
                         ? (card_width - 10) / 2
                         : card_width;
        if (tile_w > 240)
            tile_w = 240;
        int tile_h = (tile_w * 3) / 4;
        if (tile_h < 110)
            tile_h = 110;
        if (tile_h > 180)
            tile_h = 180;
        int vx = x;
        if (g.camera_enabled) {
            add_card(g.voice_content, vx, y, tile_w, tile_h + 24,
                     COLOR_SURFACE, 8.0f);
            g.voice_local_video = aroma_video_create(
                g.voice_content, NULL, vx + 4, y + 4, tile_w - 8,
                tile_h - 4);
            if (g.voice_local_video) {
                aroma_video_set_show_controls(g.voice_local_video, false);
                aroma_video_set_corner_radius(g.voice_local_video, 6.0f);
                aroma_video_set_scale_mode(g.voice_local_video,
                                           AROMA_IMAGE_SCALE_COVER);
            }
            add_label(g.voice_content, "You (camera)", vx + 10, y + tile_h + 3,
                      LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_TEXT);
            vx += tile_w + 10;
        }
        if (g.voice_has_remote_video) {
            add_card(g.voice_content, vx, y, tile_w, tile_h + 24,
                     COLOR_SURFACE, 8.0f);
            g.voice_remote_video = aroma_video_create(
                g.voice_content, NULL, vx + 4, y + 4, tile_w - 8,
                tile_h - 4);
            if (g.voice_remote_video) {
                aroma_video_set_show_controls(g.voice_remote_video, false);
                aroma_video_set_corner_radius(g.voice_remote_video, 6.0f);
                aroma_video_set_scale_mode(g.voice_remote_video,
                                           AROMA_IMAGE_SCALE_COVER);
            }
            add_label(g.voice_content, "Remote video", vx + 10, y + tile_h + 3,
                      LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_GREEN);
        }
        y += tile_h + 32;
    }

    if (local_preview) {
        add_label(g.voice_content, "No one else is here yet.", x + 4, y,
                  LABEL_STYLE_LABEL_SMALL, g.body_font, COLOR_MUTED);
        y += 28;
    } else if (connected) {
        add_label(g.voice_content, "Participants", x + 4, y,
                  LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
        y += 20;
        char path[96];
        snprintf(path, sizeof(path), "/api/channels/%d/voice/participants",
                 g.voice_channel_id);
        cJSON *root = p2p_request(&g.backend, "GET", path, NULL);
        const cJSON *participants =
            root ? cJSON_GetObjectItemCaseSensitive(root, "participants")
                 : NULL;
        if (!cJSON_IsArray(participants)) {
            add_label(g.voice_content, "Could not load voice participants.",
                      x + 8, y, LABEL_STYLE_LABEL_SMALL, g.body_font,
                      COLOR_MUTED);
            y += 28;
        } else {
            if (g.rtc) {
                char *parts_json = cJSON_PrintUnformatted(participants);
                if (parts_json) {
                    aroma_webrtc_sync_participants(g.rtc, parts_json);
                    free(parts_json);
                }
            }
            int count = cJSON_GetArraySize(participants);
            for (int i = 0; i < count && i < AROMA_RTC_MAX_PEERS; ++i) {
                const cJSON *participant =
                    cJSON_GetArrayItem(participants, i);
                const cJSON *user = cJSON_GetObjectItemCaseSensitive(
                    participant, "user");
                const cJSON *name =
                    user ? cJSON_GetObjectItemCaseSensitive(user, "displayName")
                         : NULL;
                if (!cJSON_IsString(name))
                    continue;
                int uid = json_number(participant, "userId");
                bool self_mute = cJSON_IsTrue(
                    cJSON_GetObjectItemCaseSensitive(participant, "selfMute"));
                bool video = cJSON_IsTrue(
                    cJSON_GetObjectItemCaseSensitive(participant, "video"));
                char who[96];
                snprintf(who, sizeof(who), "%s%s", name->valuestring,
                         uid == g.current_user_id ? " (you)" : "");
                char state[96];
                snprintf(state, sizeof(state), "%s%s", self_mute ? "Muted"
                                                                   : "Live",
                         video ? " · Cam" : "");
                add_card(g.voice_content, x, y, card_width, 40, COLOR_SURFACE,
                         8.0f);
                add_label(g.voice_content, who, x + 14, y + 10,
                          LABEL_STYLE_LABEL_SMALL, g.body_font, COLOR_TEXT);
                AromaNode *peer_lbl = add_label(
                    g.voice_content, state, x + card_width - 160, y + 11,
                    LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
                if (peer_lbl &&
                    g.voice_peer_label_count < AROMA_RTC_MAX_PEERS) {
                    g.voice_peer_labels[g.voice_peer_label_count] = peer_lbl;
                    g.voice_peer_user_ids[g.voice_peer_label_count] = uid;
                    ++g.voice_peer_label_count;
                }
                y += 46;
            }
        }
        cJSON_Delete(root);
    } else {
        add_label(g.voice_content, "Start a call", x + 4, y,
                  LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
        y += 20;
        int listed = 0;
        for (int i = 0; i < g.channel_count && listed < 16; ++i) {
            ChatChannel *channel = &g.channels[i];
            if (!channel->voice && !channel->direct)
                continue;
            if (channel->id < 1)
                continue;
            add_card(g.voice_content, x, y, card_width, 56, COLOR_SURFACE,
                     8.0f);
            char label[80];
            snprintf(label, sizeof(label), "%.34s", channel->name);
            add_label(g.voice_content, label, x + 14, y + 7,
                      LABEL_STYLE_LABEL_SMALL, g.body_font, COLOR_TEXT);
            char sub[128];
            if (channel->voice)
                snprintf(sub, sizeof(sub), "Voice · %.32s", channel->guild_name);
            else
                snprintf(sub, sizeof(sub), "Direct call · %.32s",
                         channel->topic[0] ? channel->topic : "Conversation");
            add_label(g.voice_content, sub, x + 14, y + 25,
                      LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
            g.voice_contexts[i].channel_index = i;
            g.voice_contexts[i].channel_id = channel->id;
            AromaNode *button = add_button(
                g.voice_content, AROMA_ICON_CALL, x + card_width - 60, y + 4,
                48, 48,
                on_voice_join_clicked, &g.voice_contexts[i],
                BUTTON_TYPE_TONAL);
            set_button_icon(button, AROMA_ICON_CALL, "Join");
            y += 62;
            ++listed;
        }
        if (listed == 0)
            add_label(g.voice_content, "No one to call yet. Add a chat first.",
                      x + 8, y, LABEL_STYLE_LABEL_SMALL, g.body_font,
                      COLOR_MUTED);
    }
    aroma_container_set_content_size(g.voice_content, dp(width), dp(y + 10));
    aroma_container_set_scroll(g.voice_content, 0, 0);
    update_voice_controls();
    if (connected)
        update_voice_live_metrics();
}

 void populate_voice_page(void)
{
    populate_voice_page_content();
    update_voice_controls();
}

 void build_voice_page(void)
{
    g.captured_page = CHAT_PAGE_VOICE;
    add_page_heading("Call",
                     "Voice and video",
                     CHAT_PAGE_VOICE);
    const int page_x = g.rail_width;
    int width = g.screen_width - page_x;
    int content_height = g.screen_height - g.nav_bar_height - 76;
    if (content_height < 100)
        content_height = 100;
    g.voice_content_width = width - 24;
    g.voice_content = aroma_container_create(
        g.root, page_x + 12, 64, width - 24, content_height);
    if (!g.voice_content) {
        fprintf(stderr, "Failed to create the voice content container\n");
        return;
    }
    capture_root_node(g.root, g.voice_content);
    make_scrollable(g.voice_content);
    aroma_container_set_scroll_direction(g.voice_content,
                                         AROMA_SCROLL_VERTICAL);
    aroma_container_set_clip_children(g.voice_content, true);
    populate_voice_page();
    set_page_nodes_hidden(CHAT_PAGE_VOICE, true);
}
