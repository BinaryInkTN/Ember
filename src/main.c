#include "app_state.h"
#if defined(__linux__) && !defined(__ANDROID__) && !defined(__EMSCRIPTEN__)
#include "aroma_native_utils.h"
#include "widgets/aroma_titlebar.h"
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#endif

#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#endif

#ifdef _WIN32
static LARGE_INTEGER g_win_frame_freq;
static LARGE_INTEGER g_win_next_frame;

static void frame_pacing_init(void)
{
    /* Default Windows timer resolution is ~15.6ms, which turns a 16ms sleep
     * into a ~31ms hitch and makes input feel frozen.  Raise it to 1ms and
     * pace against a fixed 60 Hz deadline instead of sleeping after work. */
    timeBeginPeriod(1);
    QueryPerformanceFrequency(&g_win_frame_freq);
    QueryPerformanceCounter(&g_win_next_frame);
    g_win_next_frame.QuadPart += g_win_frame_freq.QuadPart / 60;
}

static void frame_pacing_wait(void)
{
    LARGE_INTEGER now;
    for (;;) {
        QueryPerformanceCounter(&now);
        LONGLONG remaining = g_win_next_frame.QuadPart - now.QuadPart;
        if (remaining <= 0)
            break;
        double ms = (double)remaining * 1000.0 /
                    (double)g_win_frame_freq.QuadPart;
        DWORD sleep_ms = ms > 2.0 ? (DWORD)(ms - 1.0) : 1;
        Sleep(sleep_ms);
    }
    QueryPerformanceCounter(&now);
    if (g_win_next_frame.QuadPart < now.QuadPart)
        g_win_next_frame = now;
    g_win_next_frame.QuadPart += g_win_frame_freq.QuadPart / 60;
}
#endif

int main(void)
{
    memset(&g, 0, sizeof(g));
    g_pending_voice_channel = -1;
    g.captured_page = CHAT_PAGE_NONE;
    g.notifications_enabled = true;
    g.aec_enabled = true;
    g.ns_enabled = true;
    g.invite_url_channel = -1;
#ifdef __ANDROID__
    aroma_android_set_orientation_portrait();
    {
        const char *internal = aroma_android_get_internal_path();
        if (internal && internal[0]) {
            char chat_dir[900];
            snprintf(chat_dir, sizeof(chat_dir), "%s/AromaCommunity",
                     internal);
            mkdir(chat_dir, 0700);
            setenv("AROMA_CHAT_DATA_DIR", chat_dir, 1);
            setenv("HOME", internal, 1);
        }
    }
#endif
    {
        g.backend_available = p2p_connect(&g.backend);
        if (!g.backend_available) {
            fprintf(stderr, "Community chat local storage unavailable: %s\n",
                    p2p_error(&g.backend));
        }
        if (g.backend.ready && !backend_load_workspace()) {
            fprintf(stderr, "Community chat local workspace unavailable: %s\n",
                    p2p_error(&g.backend));
            g.backend.ready = false;
        }
        if (g.backend.ready) {
            g.rtc = aroma_webrtc_create(g.backend.base_url, g.backend.token,
                                        g.current_user_id);
            if (g.rtc)
                g.media_io = media_io_create(g.rtc);
        }
    }
    g.screen_width = APP_WIDTH;
    g.screen_height = APP_HEIGHT;
#if !defined(__EMSCRIPTEN__)
    {

        const char *size = getenv("AROMA_WINDOW");
        int w = 0, h = 0;
        if (size && sscanf(size, "%dx%d", &w, &h) == 2) {
            g.screen_width = clamp_int(w, 320, 3840);
            g.screen_height = clamp_int(h, 480, 2160);
        }
    }
#endif

#if defined(__EMSCRIPTEN__)
    int web_w = EM_ASM_INT({
        var el = (typeof document !== "undefined") ? document.getElementById("canvas") : null;
        if (el && el.clientWidth > 0) return el.clientWidth | 0;
        if (typeof window === "undefined") return 390;
        return Math.max(320, window.innerWidth || 390);
    });
    int web_h = EM_ASM_INT({
        var el = (typeof document !== "undefined") ? document.getElementById("canvas") : null;
        if (el && el.clientHeight > 0) return el.clientHeight | 0;
        if (typeof window === "undefined") return 740;
        return Math.max(480, window.innerHeight || 740);
    });
    g.screen_width = web_w;
    g.screen_height = web_h;
#endif
    if (!aroma_ui_init())
        return 1;
#ifdef __ANDROID__
    {
        int win_w = android_window_width_dp();
        int win_h = android_window_height_dp();
        if (win_w < 300 || win_h < 500) {
            int available_w = 0, available_h = 0;
            aroma_android_get_available_size_dp(&available_w, &available_h);
            win_w = available_w;
            win_h = available_h;
        }
        if (win_w > win_h) {
            int swap = win_w;
            win_w = win_h;
            win_h = swap;
        }
        if (win_w >= 300 && win_h >= 500) {
            g.screen_width = win_w;
            g.screen_height = win_h;
        }
    }
#endif
    if (g.screen_width < 320)
        g.screen_width = 320;
    if (g.screen_height < 480)
        g.screen_height = 480;
    load_theme();
    apply_theme();
    g.headline_font = aroma_font_create_from_memory(
        aroma_roboto_ttf, aroma_roboto_ttf_len, scaled_font_size(24));
    g.title_font = aroma_font_create_from_memory(
        aroma_roboto_ttf, aroma_roboto_ttf_len, scaled_font_size(22));
    g.body_font = aroma_font_create_from_memory(
        aroma_roboto_ttf, aroma_roboto_ttf_len, scaled_font_size(16));
    g.small_font = aroma_font_create_from_memory(
        aroma_roboto_ttf, aroma_roboto_ttf_len, scaled_font_size(14));
    g.icon_font = aroma_font_create_from_memory(icon_ttf, icon_ttf_len, scaled_font_size(24));
    g.logo_icon_font = aroma_font_create_from_memory(icon_ttf, icon_ttf_len,
                                                     scaled_font_size(28));
    if (!g.headline_font || !g.title_font || !g.body_font || !g.small_font ||
        !g.icon_font || !g.logo_icon_font) {
        fprintf(stderr, "Failed to create community chat fonts\n");
        destroy_fonts();
        aroma_ui_shutdown();
        return 1;
    }
    g.window = aroma_ui_create_window("Ember", g.screen_width,
                                      g.screen_height);
    if (!g.window) {
        destroy_fonts();
        aroma_ui_shutdown();
        return 1;
    }
#if defined(__linux__) && !defined(__ANDROID__) && !defined(__EMSCRIPTEN__)
    {
        Display *display = (Display *)aroma_native_get_display_ptr();
        Window win = (Window)(uintptr_t)aroma_native_get_window_ptr(0);
        if (display && win) {
            XWindowAttributes attrs;
            int lock_w = g.screen_width;
            int lock_h = g.screen_height + AROMA_TITLEBAR_HEIGHT;
            if (XGetWindowAttributes(display, win, &attrs) &&
                attrs.width > 0 && attrs.height > 0) {
                lock_w = attrs.width;
                lock_h = attrs.height;
            }
            XSizeHints *hints = XAllocSizeHints();
            if (hints) {
                hints->flags = PMinSize | PMaxSize;
                hints->min_width = lock_w;
                hints->min_height = lock_h;
                hints->max_width = lock_w;
                hints->max_height = lock_h;
                XSetWMNormalHints(display, win, hints);
                XFree(hints);
                XFlush(display);
            }
        }
    }
#endif
#ifdef __ANDROID__
    g_android_top_inset = android_top_inset_dp();
    g_android_bottom_inset = android_nav_bottom_inset_dp();
    if (g_android_top_inset < 0)
        g_android_top_inset = 0;
    if (g_android_bottom_inset < 0)
        g_android_bottom_inset = 0;
    g.screen_height -= g_android_top_inset + g_android_bottom_inset;
    if (g.screen_height < 320)
        g.screen_height = 320;
    if (g.window) {
        AromaNode *root = (AromaNode *)g.window;
        root->content_inset_top = aroma_android_dp_to_px(g_android_top_inset);
        if (root->content_inset_top < 0)
            root->content_inset_top = 0;
    }
#endif
    g.mobile_layout = g.screen_width < 700 || g.screen_height < 520;
    g.rail_width = g.mobile_layout ? 0 : 52;
    g.header_height = g.mobile_layout ? 50 : 48;
    g.nav_bar_height = g.mobile_layout ? 80 : 0;
    g.sidebar_width = g.mobile_layout ? 0 : (g.screen_width < 680
                                ? 168
                                : clamp_int(g.screen_width / 5, 192, 280));
    g.member_width =
        (!g.mobile_layout && g.screen_width >= 1120 && g.screen_height >= 600)
            ? clamp_int(g.screen_width / 5, 260, 320)
            : 0;
    g.channel_list_width = g.mobile_layout ? (g.screen_width - 48)
                                           : (g.sidebar_width - 12);
    g.members_list_width = g.mobile_layout ? (g.screen_width - 48)
                                           : (g.member_width - 24);
    g.chat_x = g.rail_width + g.sidebar_width;
    g.chat_width = g.screen_width - g.chat_x - g.member_width;
    g.composer_y = g.mobile_layout
                       ? (g.screen_height - 64)
                       : (g.screen_height < 460 ? g.screen_height - 66
                                                : g.screen_height - 72);
    g.chat_height = g.composer_y - g.header_height - 8;
    if (g.chat_height < 120)
        g.chat_height = 120;

#if (defined(__linux__) || defined(_WIN32)) && !defined(__ANDROID__) && !defined(__EMSCRIPTEN__)
    audio_devices_refresh_async();
#endif
    bool built = build_ui();
    s_paint_root = g.root;
    refresh_theme_buttons();
    if (!built) {
        aroma_ui_destroy_window(g.window);
        destroy_fonts();
        aroma_ui_shutdown();
        return 1;
    }
    g.backend_last_poll = time(NULL);
    update_tor_status(true);
    set_status(g.backend.ready
                   ? "Connected"
                   : (g.test_mode ? "Test mode · backend unavailable"
                                  : "Finish setup to continue"));
#ifdef _WIN32
    frame_pacing_init();
#endif
    while (aroma_ui_is_running()) {
        aroma_ui_process_events();
        if (!s_locked)
            backend_poll_active_room();
        if (!s_locked || g.in_voice)
            backend_poll_gateway_and_voice();
        fp_poll();
        pin_poll();
        expire_delete_confirm();
        if (!s_locked)
            page_history();
        update_tor_status(false);
        splash_tick();
        legal_tick();
        poll_qr_scan();
        aroma_ui_render(g.window);
#ifdef __EMSCRIPTEN__
        emscripten_sleep(16);
#elif defined(_WIN32)
        frame_pacing_wait();
#elif !defined(__ANDROID__)
        struct timespec delay = {0, 16000000L};
        nanosleep(&delay, NULL);
#endif
    }
    if (g.in_voice)
        (void)backend_leave_voice();
    voice_note_cancel();
    voice_note_halt();
    qr_scan_join();
    if (g.media_io)
        media_io_destroy(g.media_io);
    if (g.rtc)
        aroma_webrtc_destroy(g.rtc);
    p2p_shutdown(&g.backend);
    fp_stop();
    free(g.local_video_rgba);
    free(g.remote_video_rgba);
    aroma_ui_destroy_window(g.window);
    destroy_fonts();
    aroma_ui_shutdown();
#ifdef _WIN32
    timeEndPeriod(1);
#endif
    return 0;


}

#ifdef __ANDROID__
void android_main(struct android_app *state)
{
    aroma_android_set_app(state);
    main();
}
#endif
