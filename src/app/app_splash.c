#include "app_state.h"
#include <stdlib.h>

typedef struct {
    AromaNode *node;
    bool was_hidden;
} SplashHiddenChild;

static SplashHiddenChild *s_splash_hidden;
static size_t s_splash_hidden_count;

void splash_hide_background(void)
{
    if (!s_splash_on || !s_splash || !g.root || s_splash_hidden)
        return;
    size_t count = (size_t)g.root->child_count;
    if (count == 0)
        return;
    s_splash_hidden = calloc(count, sizeof(*s_splash_hidden));
    if (!s_splash_hidden)
        return;
    s_splash_hidden_count = 0;
    for (size_t i = 0; i < count; ++i) {
        AromaNode *child = g.root->child_nodes[i];
        if (!child || child == s_splash)
            continue;
        s_splash_hidden[s_splash_hidden_count].node = child;
        s_splash_hidden[s_splash_hidden_count].was_hidden = child->is_hidden;
        s_splash_hidden_count++;
        /* The splash card is fully opaque and covers the window during
         * startup.  Hiding the page tree beneath it avoids redrawing and
         * traversing hundreds of widgets for every splash animation frame. */
        child->is_hidden = true;
    }
}

static void splash_restore_background(void)
{
    if (!s_splash_hidden)
        return;
    for (size_t i = 0; i < s_splash_hidden_count; ++i) {
        if (!s_splash_hidden[i].was_hidden && s_splash_hidden[i].node)
            aroma_node_set_hidden(s_splash_hidden[i].node, false);
    }
    free(s_splash_hidden);
    s_splash_hidden = NULL;
    s_splash_hidden_count = 0;
}

 void update_tor_status(bool force)
{
#ifndef __EMSCRIPTEN__
    static time_t last;
    static char shown[64];
    time_t now = time(NULL);
    if (!force && now == last) {
        return;
    }
    last = now;
    int percent = 0;
    char text[64] = "Tor is off";
    uint32_t color = COLOR_MUTED;
    NatState state = nat_status(&percent);
    s_tor_state = state;
    s_tor_percent = percent;
    switch (state) {
    case NAT_CONNECTING:
        if (nat_attempt() > 1)
            snprintf(text, sizeof(text), "Retrying Tor (%d of %d), %d%%",
                     nat_attempt(), NAT_MAX_ATTEMPTS, percent);
        else
            snprintf(text, sizeof(text), "Connecting to Tor, %d%%", percent);
        break;
    case NAT_READY:
        text[0] = '\0';
        break;
    case NAT_FAILED:
        snprintf(text, sizeof(text), "Tor unreachable. Still retrying");
        color = 0xFFB3261E;
        break;
    default:
        break;
    }
    if (!force && strcmp(text, shown) == 0)
        return;
    snprintf(shown, sizeof(shown), "%s", text);
    AromaNode *labels[] = {s_tor_main, s_tor_friends, s_tor_setup,
                           s_splash_note};
    for (int i = 0; i < 4; ++i) {
        if (labels[i]) {
            aroma_label_set_text(labels[i], text);
            aroma_label_set_color(labels[i], color);
        }
    }
    if (s_splash_note)
        center_label_x(s_splash_note, g.screen_width / 2, g.small_font);
#else
    (void)force;
#endif
}


static const float FIRE_OUTER[][2] = {
    {13.53f, 0.79f}, {13.62f, 1.12f}, {13.73f, 1.62f}, {13.87f, 2.26f},
    {14.01f, 3.01f}, {14.12f, 3.81f}, {14.21f, 4.65f}, {14.24f, 5.47f},
    {14.18f, 6.22f}, {14.00f, 6.92f}, {13.70f, 7.56f}, {13.31f, 8.11f},
    {12.81f, 8.56f}, {12.23f, 8.91f}, {11.57f, 9.12f}, {10.83f, 9.20f},
    {10.08f, 9.12f}, {9.39f, 8.91f}, {8.77f, 8.56f}, {8.24f, 8.11f},
    {7.80f, 7.56f}, {7.48f, 6.92f}, {7.27f, 6.22f}, {7.20f, 5.47f},
    {7.23f, 5.11f}, {6.51f, 6.04f}, {5.87f, 7.04f}, {5.32f, 8.09f},
    {4.86f, 9.19f}, {4.49f, 10.33f}, {4.22f, 11.52f}, {4.06f, 12.75f},
    {4.00f, 14.00f}, {4.16f, 15.61f}, {4.63f, 17.11f}, {5.37f, 18.47f},
    {6.34f, 19.66f}, {7.53f, 20.63f}, {8.89f, 21.37f}, {10.39f, 21.84f},
    {12.00f, 22.00f}, {13.61f, 21.84f}, {15.11f, 21.37f}, {16.47f, 20.63f},
    {17.66f, 19.66f}, {18.63f, 18.47f}, {19.37f, 17.11f}, {19.84f, 15.61f},
    {20.00f, 14.00f}, {19.88f, 12.01f}, {19.53f, 10.08f}, {18.97f, 8.24f},
    {18.22f, 6.49f}, {17.27f, 4.84f}, {16.17f, 3.32f}, {14.90f, 1.92f},
    {13.50f, 0.67f}};
static const float FIRE_INNER[][2] = {
    {11.06f, 18.94f}, {10.46f, 18.75f}, {9.91f, 18.47f}, {9.43f, 18.08f},
    {9.04f, 17.62f}, {8.74f, 17.08f}, {8.56f, 16.49f}, {8.49f, 15.86f},
    {8.54f, 15.28f}, {8.68f, 14.74f}, {8.92f, 14.26f}, {9.24f, 13.83f},
    {9.64f, 13.46f}, {10.12f, 13.15f}, {10.67f, 12.91f}, {11.30f, 12.74f},
    {11.96f, 12.58f}, {12.63f, 12.38f}, {13.27f, 12.13f}, {13.89f, 11.83f},
    {14.48f, 11.48f}, {15.02f, 11.09f}, {15.50f, 10.65f}, {15.92f, 10.16f},
    {16.06f, 10.65f}, {16.18f, 11.14f}, {16.28f, 11.64f}, {16.36f, 12.14f},
    {16.43f, 12.65f}, {16.47f, 13.16f}, {16.50f, 13.68f}, {16.51f, 14.20f},
    {16.41f, 15.17f}, {16.13f, 16.07f}, {15.69f, 16.88f}, {15.10f, 17.59f},
    {14.39f, 18.18f}, {13.58f, 18.62f}, {12.68f, 18.90f}, {11.71f, 19.00f}};

static bool in_polygon(const float (*p)[2], int n, float x, float y)
{
    bool inside = false;
    for (int i = 0, j = n - 1; i < n; j = i++)
        if ((p[i][1] > y) != (p[j][1] > y) &&
            x < (p[j][0] - p[i][0]) * (y - p[i][1]) / (p[j][1] - p[i][1]) +
                    p[i][0])
            inside = !inside;
    return inside;
}


static uint32_t fire_color(float x, float y)
{
    bool fill =
        in_polygon(FIRE_OUTER, sizeof(FIRE_OUTER) / sizeof(FIRE_OUTER[0]), x,
                   y) &&
        !in_polygon(FIRE_INNER, sizeof(FIRE_INNER) / sizeof(FIRE_INNER[0]), x,
                    y);
    return fill ? 0xE8651A : 0xFFFFFF;
}


 void draw_qr_logo(uint8_t *rgba, int side, int symbol, int scale)
{
    int badge = symbol / 5, ring = scale / 2;
    int start = (side - badge) / 2;
    for (int y = start - ring; y < start + badge + ring; ++y) {
        for (int x = start - ring; x < start + badge + ring; ++x) {
            uint8_t *p = &rgba[(y * side + x) * 4];
            int bx = x - start, by = y - start;
            uint32_t color = 0xFFFFFF;
            if (bx >= 0 && by >= 0 && bx < badge && by < badge) {


                float unit = badge * 0.95f / 22.0f;
                unsigned red = 0, green = 0, blue = 0;
                for (int s = 0; s < 9; ++s) {
                    float px = bx + (s % 3 + 0.5f) / 3.0f;
                    float py = by + (s / 3 + 0.5f) / 3.0f;
                    uint32_t c = fire_color(12.0f + (px - badge / 2.0f) / unit,
                                            11.3f + (py - badge / 2.0f) / unit);
                    if (c != 0xFFFFFF)
                        c = COLOR_PRIMARY_CONTAINER & 0xFFFFFF;
                    red += c >> 16;
                    green += (c >> 8) & 0xFF;
                    blue += c & 0xFF;
                }
                color = (red / 9) << 16 | (green / 9) << 8 | (blue / 9);
            }
            p[0] = (uint8_t)(color >> 16);
            p[1] = (uint8_t)(color >> 8);
            p[2] = (uint8_t)color;
        }
    }
}


#define LOGO 192

static int64_t splash_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static uint32_t mix(uint32_t a, uint32_t b, int t)
{
    uint32_t out = 0;
    for (int s = 0; s < 24; s += 8)
        out |= ((((a >> s) & 255) * (255 - t) + ((b >> s) & 255) * t) / 255) << s;
    return out;
}

static void put_pixel(uint8_t *p, uint32_t c)
{
    p[0] = (uint8_t)(c >> 16);
    p[1] = (uint8_t)(c >> 8);
    p[2] = (uint8_t)c;
    p[3] = 255;
}

#define MASK 128
static uint8_t s_flame[MASK * MASK];


static void flame_mask(void)
{
    /* Sample the emblem at a modest resolution; flame_at() bilinearly
     * interpolates it for the 96px splash artwork.  The old 256x256 grid with
     * 16x supersampling cost over a million polygon tests during startup. */
    static const float offs[4][2] = {
        {0.25f, 0.25f}, {0.75f, 0.25f}, {0.25f, 0.75f}, {0.75f, 0.75f}
    };
    for (int y = 0; y < MASK; ++y) {
        for (int x = 0; x < MASK; ++x) {
            int hit = 0;
            for (int i = 0; i < 4; ++i) {
                float sx = (x + offs[i][0]) * 24.0f / MASK;
                float sy = (y + offs[i][1]) * 24.0f / MASK;
                hit += fire_color(sx, sy) != 0xFFFFFF;
            }
            s_flame[y * MASK + x] = (uint8_t)(hit * 255 / 4);
        }
    }
}


static int flame_at(float u, float v)
{
    float x = u * MASK / 24 - 0.5f, y = v * MASK / 24 - 0.5f;
    if (x < 0 || y < 0 || x >= MASK - 1 || y >= MASK - 1)
        return 0;
    int ix = (int)x, iy = (int)y;
    float fx = x - ix, fy = y - iy;
    const uint8_t *p = &s_flame[iy * MASK + ix];
    float top = p[0] + (p[1] - p[0]) * fx;
    float low = p[MASK] + (p[MASK + 1] - p[MASK]) * fx;
    return (int)(top + (low - top) * fy + 0.5f);
}


static void splash_flame(float t)
{
    static uint8_t rgba[LOGO * LOGO * 4];
    uint32_t bg = COLOR_CANVAS & 0xFFFFFF;
    /* Solid flat iconic flame — no gradient */
    uint32_t color = COLOR_PRIMARY & 0xFFFFFF;
    const float unit = LOGO * 0.80f / 22.0f;
    const float base = LOGO / 2.0f + 10.7f * unit;
    float pulse = sinf(t * 2.8f);
    float wide = unit * (1.0f + 0.015f * pulse);
    float tall = unit * (1.0f - 0.020f * pulse);
    for (int y = 0; y < LOGO; ++y) {
        float v = 22.0f + (y + 0.5f - base) / tall;
        float high = (22.0f - v) / 22.0f;
        high = high < 0 ? 0 : high > 1 ? 1 : high;
        float sway = high * high * (0.35f * sinf(t * 3.8f - high * 2.0f));
        for (int x = 0; x < LOGO; ++x) {
            float u = 12.0f + (x + 0.5f - LOGO / 2.0f) / wide - sway;
            put_pixel(&rgba[(y * LOGO + x) * 4],
                      mix(bg, color, flame_at(u, v)));
        }
    }
    aroma_video_push_frame(s_splash_art, rgba, LOGO, LOGO);
}

static bool on_splash_skip(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    splash_close();
    return true;
}

void splash_close(void)
{
    if (!s_splash_on)
        return;
    s_splash_on = false;
    splash_restore_background();
    if (s_splash)
        aroma_node_set_hidden(s_splash, true);
    aroma_ui_request_redraw(NULL);
}


 bool splash_build(void)
{
#ifndef __EMSCRIPTEN__
    int cx = g.screen_width / 2, top = g.screen_height / 2 - 150;
    s_splash = add_card(g.root, 0, 0, g.screen_width, g.screen_height + 100,
                        COLOR_CANVAS, 0);
    if (!s_splash)
        return false;
    aroma_node_set_z_index(s_splash, 900);
    s_splash_art = aroma_video_create(s_splash, NULL, cx - 48, top, 96, 96);
    AromaNode *title = add_label(s_splash, "Ember", cx, top + 116,
                                 LABEL_STYLE_LABEL_LARGE, g.headline_font,
                                 COLOR_TEXT);
    AromaNode *badge = add_card(s_splash, cx - 30, top + 160, 60, 22,
                                mix(COLOR_CANVAS & 0xFFFFFF,
                                    COLOR_PRIMARY & 0xFFFFFF, 56), 11);
    AromaNode *alpha = add_label(s_splash, "Alpha", cx, top + 163,
                                 LABEL_STYLE_LABEL_SMALL, g.small_font,
                                 COLOR_PRIMARY);
    s_splash_bar = aroma_progressbar_create(s_splash, cx - 90, top + 212, 180, 4,
                                            PROGRESS_TYPE_DETERMINATE);
    s_splash_note = add_label(s_splash, "Starting", cx, top + 232,
                              LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
    s_splash_skip = add_button(s_splash, "Continue offline", cx - 100, top + 272,
                               200, 44, on_splash_skip, NULL, BUTTON_TYPE_TONAL);
    if (!s_splash_art || !title || !badge || !alpha || !s_splash_bar ||
        !s_splash_note || !s_splash_skip)
        return false;
    aroma_video_set_show_controls(s_splash_art, false);
    aroma_video_set_corner_radius(s_splash_art, 0.0f);
    aroma_video_set_scale_mode(s_splash_art, AROMA_IMAGE_SCALE_COVER);
    aroma_node_set_z_index(s_splash_art, 901);
    aroma_node_set_z_index(title, 901);
    aroma_node_set_z_index(badge, 901);
    aroma_node_set_z_index(alpha, 902);
    aroma_node_set_z_index(s_splash_bar, 901);
    aroma_node_set_z_index(s_splash_note, 901);
    aroma_node_set_z_index(s_splash_skip, 901);
    center_label_x(title, cx, g.headline_font);
    center_label_x(alpha, cx, g.small_font);
    center_label_x(s_splash_note, cx, g.small_font);
    aroma_node_set_hidden(s_splash_skip, true);
    flame_mask();
    s_splash_on = true;
#endif
    return true;
}


 void splash_tick(void)
{
    static int64_t start, last, full_at;
    static float shown;
    if (!s_splash_on || s_locked)
        return;
    int64_t now = splash_ms();
    if (!start) {
        start = now;
    }
    if (now - last < 33)
        return;
    last = now;
    float target = s_tor_state == NAT_READY ? 100.0f
                   : s_tor_percent > 3     ? (float)s_tor_percent
                                           : 3.0f;
    shown += (target - shown) * 0.15f;
    if (s_tor_state == NAT_READY && shown > 99.0f && !full_at)
        full_at = now;

    if ((full_at && now - full_at > 350) || s_tor_state == NAT_FAILED ||
        (s_tor_state == NAT_OFF && now - start > 3000)) {
        splash_close();
        return;
    }
#ifndef __EMSCRIPTEN__
    if (now - start > 15000 || nat_attempt() > 1)
        aroma_node_set_hidden(s_splash_skip, false);
#endif
    splash_flame((now - start) / 1000.0f);
    aroma_progressbar_set_progress(s_splash_bar, shown / 100.0f);
    aroma_ui_set_focused_node(NULL);
}
