#include "app_state.h"


static struct {
    AromaNode *card, *view, *title, *note, *prev, *next, *save;
    int w, h, channel, message, count, pos, index[10];
    bool open, loading;
    time_t since;
    uint8_t *frame;
    char path[1024];
} s_view;


static void viewer_draw(const uint8_t *src, int sw, int sh)
{
    int w = s_view.w, h = s_view.h, dw = w, dh = h;
    uint32_t bg = COLOR_CANVAS;
    if (src) {
        if ((int64_t)sw * h > (int64_t)sh * w) dh = (int)((int64_t)sh * w / sw);
        else dw = (int)((int64_t)sw * h / sh);
        if (dw < 1) dw = 1;
        if (dh < 1) dh = 1;
    }
    int ox = (w - dw) / 2, oy = (h - dh) / 2;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            unsigned c[3] = {(bg >> 16) & 255, (bg >> 8) & 255, bg & 255};
            int px = x - ox, py = y - oy;
            if (src && px >= 0 && py >= 0 && px < dw && py < dh) {
                int x0 = (int)((int64_t)px * sw / dw), x1 = (int)((int64_t)(px + 1) * sw / dw);
                int y0 = (int)((int64_t)py * sh / dh), y1 = (int)((int64_t)(py + 1) * sh / dh);
                if (x1 <= x0) x1 = x0 + 1;
                if (y1 <= y0) y1 = y0 + 1;
                uint64_t sum[3] = {0}, n = 0;
                for (int j = y0; j < y1; ++j)
                    for (int i = x0; i < x1; ++i, ++n) {
                        const uint8_t *p = src + ((size_t)j * sw + i) * 4;
                        for (int k = 0; k < 3; ++k)
                            sum[k] += (p[k] * p[3] + c[k] * (255 - p[3])) / 255;
                    }
                for (int k = 0; k < 3; ++k) c[k] = (unsigned)(sum[k] / n);
            }
            uint8_t *d = s_view.frame + ((size_t)y * w + x) * 4;
            d[0] = (uint8_t)c[0];
            d[1] = (uint8_t)c[1];
            d[2] = (uint8_t)c[2];
            d[3] = 255;
        }
    }
    aroma_video_push_frame(s_view.view, s_view.frame, w, h);
}

static void viewer_note(const char *text)
{
    aroma_label_set_text(s_view.note, text);
    center_label_x(s_view.note, g.screen_width / 2, g.small_font);
    aroma_node_invalidate(s_view.card);
    aroma_ui_request_redraw(NULL);
}


 void viewer_poll(void)
{
    if (!s_view.open || !s_view.loading) return;
    char path[1024];
    int state = p2p_attachment(s_view.channel, s_view.message,
                               s_view.index[s_view.pos], path, sizeof(path));
    if (state <= 0) {
        int pct = 0, done = 0, total = 0;
        bool is_up = false;
        if (state == 0 && p2p_transfer_progress(&pct, &done, &total, &is_up) && !is_up) {
            char msg[64];
            snprintf(msg, sizeof(msg), "Downloading… %d%%", pct);
            viewer_note(msg);
        }
        if (state < 0 && time(NULL) - s_view.since > 90) {
            s_view.loading = false;
            viewer_note("Unavailable. The sender must be online.");
        }
        return;
    }
    s_view.loading = false;
    int w = 0, h = 0;
    uint8_t *pixels = image_load_rgba(path, &w, &h);
    if (!pixels) {
        viewer_note("This photo could not be opened.");
        return;
    }
    snprintf(s_view.path, sizeof(s_view.path), "%s", path);
    viewer_draw(pixels, w, h);
    free(pixels);
    viewer_note("");
}

static void viewer_show(int pos)
{
    s_view.pos = (pos + s_view.count) % s_view.count;
    s_view.loading = true;
    s_view.since = time(NULL);
    s_view.path[0] = '\0';
    char title[32];
    snprintf(title, sizeof(title), "Photo %d of %d", s_view.pos + 1, s_view.count);
    aroma_label_set_text(s_view.title, title);
    center_label_x(s_view.title, g.screen_width / 2, g.title_font);
    aroma_node_set_hidden(s_view.prev, s_view.count < 2);
    aroma_node_set_hidden(s_view.next, s_view.count < 2);
    viewer_draw(NULL, 0, 0);
    viewer_note("Loading...");
}

 bool viewer_is_open(void)
{
    return s_view.open;
}

void viewer_close(void)
{
    s_view.open = s_view.loading = false;
    aroma_node_set_hidden(s_view.card, true);
    aroma_ui_request_redraw(NULL);
}

static bool on_viewer_button(AromaNode *node, void *user_data)
{
    (void)node;
    int action = (int)(intptr_t)user_data;
    if (!s_view.open) return false;
    if (action == 0) viewer_close();
    else if (action == 2) {
        if (s_view.path[0]) save_file(s_view.path);
    } else viewer_show(s_view.pos + action);
    return true;
}


 bool viewer_key(uint32_t key)
{
    if (!s_view.open) return false;
    if (key == 27 || key == 256 || key == 0xff1b) viewer_close();
    else if (s_view.count > 1 && (key == 263 || key == 0xff51)) viewer_show(s_view.pos - 1);
    else if (s_view.count > 1 && (key == 262 || key == 0xff53)) viewer_show(s_view.pos + 1);
    return true;
}

 bool on_view_images(AromaNode *node, void *user_data)
{
    (void)node;
    int id = (int)(intptr_t)user_data;
    if (!s_view.card || g.active_channel < 0 || g.active_channel >= g.channel_count)
        return true;
    s_view.count = 0;
    const ChatChannel *channel = &g.channels[g.active_channel];
    for (int m = 0; m < channel->message_count; ++m) {
        if (channel->messages[m].id != id) continue;
        unsigned mask = channel->messages[m].image_mask;
        for (int i = 0; i < 10; ++i)
            if (mask & (1u << i)) s_view.index[s_view.count++] = i;
        break;
    }
    if (!s_view.count) return true;
    s_view.channel = g.channels[g.active_channel].id;
    s_view.message = id;
    s_view.open = true;
    aroma_ui_set_focused_node(NULL);
    aroma_node_set_hidden(s_view.card, false);
    viewer_show(0);
    return true;
}

 bool viewer_build(void)
{
    int sw = g.screen_width, sh = g.screen_height, cx = sw / 2;
    s_view.w = sw - 24;
    s_view.h = sh - 164;
    if (s_view.w < 1 || s_view.h < 1) return false;
    s_view.frame = malloc((size_t)s_view.w * s_view.h * 4);
    s_view.card = add_card(g.root, 0, 0, sw, sh + 100, COLOR_CANVAS, 0);
    if (!s_view.frame || !s_view.card) return false;
    s_view.title = add_label(s_view.card, "Photo", cx, 18, LABEL_STYLE_LABEL_LARGE,
                             g.title_font, COLOR_PRIMARY);
    s_view.view = aroma_video_create(s_view.card, NULL, 12, 56, s_view.w, s_view.h);
    s_view.note = add_label(s_view.card, "Loading...", cx, 56 + s_view.h + 8,
                            LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_PRIMARY);
    s_view.prev = add_button(s_view.card, "Prev", cx - 168, sh - 64, 76, 48,
                             on_viewer_button, (void *)(intptr_t)-1, BUTTON_TYPE_TONAL);
    s_view.save = add_button(s_view.card, "Save", cx - 84, sh - 64, 80, 48,
                             on_viewer_button, (void *)(intptr_t)2, BUTTON_TYPE_TONAL);
    AromaNode *close = add_button(s_view.card, "Close", cx + 4, sh - 64, 80, 48,
                                  on_viewer_button, (void *)(intptr_t)0, BUTTON_TYPE_TONAL);
    s_view.next = add_button(s_view.card, "Next", cx + 92, sh - 64, 76, 48,
                             on_viewer_button, (void *)(intptr_t)1, BUTTON_TYPE_TONAL);
    AromaNode *nodes[] = {s_view.title, s_view.view, s_view.note, s_view.prev,
                          s_view.save, close, s_view.next};
    aroma_node_set_z_index(s_view.card, 900);
    for (int i = 0; i < 7; ++i) {
        if (!nodes[i]) return false;
        aroma_node_set_z_index(nodes[i], 901);
    }
    aroma_video_set_show_controls(s_view.view, false);
    aroma_node_set_hidden(s_view.card, true);
    return true;
}
