#include "app_state.h"
#include "aroma_gesture.h"


static struct {
    AromaNode *card, *view, *title, *note, *prev, *next, *save, *bar;
    int w, h, channel, message, count, pos, index[10];
    bool open, loading;
    time_t since;
    uint8_t *frame;
    char path[1024];
    uint8_t *pixels;          /* decoded photo, kept for zooming */
    int pw, ph;
    float zoom, cx, cy;       /* cx, cy: photo point shown at the middle, 0..1 */
    float pinch_zoom;
    bool pinching;
    int pan_sx, pan_sy, pan_x, pan_y;
    bool panning;
    AromaGestureObserver *gestures;
} s_view;

#define ZOOM_MAX 6.0f


static float fit_scale(void)
{
    float a = (float)s_view.w / s_view.pw, b = (float)s_view.h / s_view.ph;
    return a < b ? a : b;
}

static void viewer_draw(const uint8_t *src, int sw, int sh)
{
    int w = s_view.w, h = s_view.h;
    uint32_t bg = COLOR_CANVAS;
    float scale = 1.0f, left = 0.0f, top = 0.0f; /* left, top: in source pixels */
    if (src) {
        scale = fit_scale() * s_view.zoom;
        float vw = w / scale, vh = h / scale;
        /* centre a small axis, stop a large one at its edges */
        float cx = s_view.cx * sw, cy = s_view.cy * sh;
        if (vw >= sw) cx = sw / 2.0f;
        else if (cx < vw / 2) cx = vw / 2;
        else if (cx > sw - vw / 2) cx = sw - vw / 2;
        if (vh >= sh) cy = sh / 2.0f;
        else if (cy < vh / 2) cy = vh / 2;
        else if (cy > sh - vh / 2) cy = sh - vh / 2;
        s_view.cx = cx / sw;
        s_view.cy = cy / sh;
        left = cx - vw / 2;
        top = cy - vh / 2;
    }
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            unsigned c[3] = {(bg >> 16) & 255, (bg >> 8) & 255, bg & 255};
            float fx = left + x / scale, fy = top + y / scale;
            if (src && fx >= 0 && fy >= 0 && fx < sw && fy < sh) {
                int x0 = (int)fx, x1 = (int)(fx + 1 / scale);
                int y0 = (int)fy, y1 = (int)(fy + 1 / scale);
                if (x1 <= x0) x1 = x0 + 1;
                if (y1 <= y0) y1 = y0 + 1;
                if (x1 > sw) x1 = sw;
                if (y1 > sh) y1 = sh;
                /* fewer samples while zooming, to keep gestures responsive */
                int xs = s_view.zoom > 1.0f && x1 - x0 > 2 ? (x1 - x0 + 1) / 2 : 1;
                int ys = s_view.zoom > 1.0f && y1 - y0 > 2 ? (y1 - y0 + 1) / 2 : 1;
                uint64_t sum[3] = {0}, n = 0;
                for (int j = y0; j < y1; j += ys)
                    for (int i = x0; i < x1; i += xs, ++n) {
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


 static void viewer_redraw(void)
{
    if (!s_view.pixels) return;
    viewer_draw(s_view.pixels, s_view.pw, s_view.ph);
    aroma_node_invalidate(s_view.card);
    aroma_ui_request_redraw(NULL);
}

static void viewer_drop(void)
{
    free(s_view.pixels);
    s_view.pixels = NULL;
    s_view.zoom = 1.0f;
    s_view.cx = s_view.cy = 0.5f;
    s_view.pinching = s_view.panning = false;
}

/* screen pixels -> frame pixels */
static bool to_frame(int sx, int sy, float *fx, float *fy)
{
    AromaRect *r = aroma_node_get_rect(s_view.view);
    if (!r || r->width <= 0 || r->height <= 0) return false;
    *fx = (float)(sx - r->x) * s_view.w / r->width;
    *fy = (float)(sy - r->y) * s_view.h / r->height;
    return true;
}

/* Zoom so the photo point under (fx, fy) stays under it. */
static void zoom_to(float zoom, float fx, float fy)
{
#ifdef __ANDROID__
    zoom = 1.0f; /* no zoom on Android: pinch, double tap and wheel do nothing */
#endif
    if (!s_view.pixels) return;
    if (zoom < 1.0f) zoom = 1.0f;
    if (zoom > ZOOM_MAX) zoom = ZOOM_MAX;
    float dx = fx - s_view.w / 2.0f, dy = fy - s_view.h / 2.0f;
    float k = 1 / (fit_scale() * s_view.zoom) - 1 / (fit_scale() * zoom);
    s_view.cx += dx * k / s_view.pw;
    s_view.cy += dy * k / s_view.ph;
    s_view.zoom = zoom;
    viewer_redraw();
}

static void viewer_show(int pos);

static void on_viewer_gesture(const AromaGestureEvent *ev, void *user_data)
{
    (void)user_data;
    float fx = 0, fy = 0;
    if (!s_view.open || !s_view.pixels || !to_frame(ev->x, ev->y, &fx, &fy))
        return;
    if (ev->type == AROMA_GESTURE_PINCH) {
        if (!s_view.pinching) {
            s_view.pinching = true;
            s_view.pinch_zoom = s_view.zoom;
        }
        s_view.panning = false;
        zoom_to(s_view.pinch_zoom * ev->scale, s_view.w / 2.0f, s_view.h / 2.0f);
    } else if (ev->type == AROMA_GESTURE_DOUBLE_TAP) {
        zoom_to(s_view.zoom > 1.0f ? 1.0f : 2.5f, fx, fy);
    } else if (ev->type == AROMA_GESTURE_PAN && s_view.zoom > 1.0f) {
        AromaRect *r = aroma_node_get_rect(s_view.view);
        if (!s_view.panning || ev->start_x != s_view.pan_sx ||
            ev->start_y != s_view.pan_sy) {
            s_view.panning = true;
            s_view.pan_sx = s_view.pan_x = ev->start_x;
            s_view.pan_sy = s_view.pan_y = ev->start_y;
        }
        float k = fit_scale() * s_view.zoom;
        s_view.cx -= (float)(ev->x - s_view.pan_x) * s_view.w / r->width / k / s_view.pw;
        s_view.cy -= (float)(ev->y - s_view.pan_y) * s_view.h / r->height / k / s_view.ph;
        s_view.pan_x = ev->x;
        s_view.pan_y = ev->y;
        viewer_redraw();
    } else if (s_view.zoom <= 1.0f && s_view.count > 1) {
        if (ev->type == AROMA_GESTURE_SWIPE_LEFT) viewer_show(s_view.pos + 1);
        else if (ev->type == AROMA_GESTURE_SWIPE_RIGHT) viewer_show(s_view.pos - 1);
    }
}

/* wheel zoom on desktop; lifting a finger ends the current pinch or pan */
static bool on_viewer_event(AromaEvent *event, void *user_data)
{
    (void)user_data;
    if (!s_view.open) return false;
    if (event->event_type == EVENT_TYPE_MOUSE_SCROLL) {
        float fx, fy;
        if (to_frame(event->data.mouse.x, event->data.mouse.y, &fx, &fy) &&
            event->data.mouse.scroll_y != 0)
            zoom_to(s_view.zoom * (event->data.mouse.scroll_y > 0 ? 1.25f : 0.8f),
                    fx, fy);
        return true;
    }
    s_view.pinching = s_view.panning = false;
    return false;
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
            aroma_node_set_hidden(s_view.bar, false);
            aroma_progressbar_set_progress(s_view.bar, pct / 100.0f);
            viewer_note(msg);
        }
        if (state < 0 && time(NULL) - s_view.since > 90) {
            s_view.loading = false;
            aroma_node_set_hidden(s_view.bar, true);
            viewer_note("Unavailable. The sender must be online.");
        }
        return;
    }
    s_view.loading = false;
    aroma_node_set_hidden(s_view.bar, true);
    int w = 0, h = 0;
    uint8_t *pixels = image_load_rgba(path, &w, &h);
    if (!pixels) {
        viewer_note("This photo could not be opened.");
        return;
    }
    snprintf(s_view.path, sizeof(s_view.path), "%s", path);
    viewer_drop();
    s_view.pixels = pixels;
    s_view.pw = w;
    s_view.ph = h;
    viewer_draw(pixels, w, h);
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
    viewer_drop();
    viewer_draw(NULL, 0, 0);
    aroma_node_set_hidden(s_view.bar, true);
    viewer_note("Loading...");
}

 bool viewer_is_open(void)
{
    return s_view.open;
}

void viewer_close(void)
{
    s_view.open = s_view.loading = false;
    viewer_drop();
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

 bool viewer_open(int id, int attachment)
{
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
    int start = 0;
    for (int i = 0; i < s_view.count; ++i)
        if (s_view.index[i] == attachment) start = i;
    viewer_show(start);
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
    s_view.bar = aroma_progressbar_create(s_view.card, 24, sh - 76, sw - 48, 4,
                                          PROGRESS_TYPE_DETERMINATE);
    s_view.prev = add_button(s_view.card, "Prev", cx - 168, sh - 64, 76, 48,
                             on_viewer_button, (void *)(intptr_t)-1, BUTTON_TYPE_TONAL);
    s_view.save = add_button(s_view.card, "Save", cx - 84, sh - 64, 80, 48,
                             on_viewer_button, (void *)(intptr_t)2, BUTTON_TYPE_TONAL);
    AromaNode *close = add_button(s_view.card, "Close", cx + 4, sh - 64, 80, 48,
                                  on_viewer_button, (void *)(intptr_t)0, BUTTON_TYPE_TONAL);
    s_view.next = add_button(s_view.card, "Next", cx + 92, sh - 64, 76, 48,
                             on_viewer_button, (void *)(intptr_t)1, BUTTON_TYPE_TONAL);
    AromaNode *nodes[] = {s_view.title, s_view.view, s_view.note, s_view.prev,
                          s_view.save, close, s_view.next, s_view.bar};
    aroma_node_set_z_index(s_view.card, 900);
    for (int i = 0; i < 8; ++i) {
        if (!nodes[i]) return false;
        aroma_node_set_z_index(nodes[i], 901);
    }
    aroma_video_set_show_controls(s_view.view, false);
    aroma_gesture_unobserve(s_view.gestures);
    s_view.gestures = aroma_gesture_observe(
        s_view.view,
        AROMA_GESTURE_PINCH | AROMA_GESTURE_PAN | AROMA_GESTURE_DOUBLE_TAP |
            AROMA_GESTURE_SWIPE_LEFT | AROMA_GESTURE_SWIPE_RIGHT,
        on_viewer_gesture, NULL);
    aroma_event_subscribe(s_view.view->node_id, EVENT_TYPE_MOUSE_SCROLL,
                          on_viewer_event, NULL, 60);
    aroma_event_subscribe(s_view.view->node_id, EVENT_TYPE_TOUCH_UP,
                          on_viewer_event, NULL, 60);
    aroma_node_set_hidden(s_view.bar, true);
    aroma_node_set_hidden(s_view.card, true);
    return true;
}
