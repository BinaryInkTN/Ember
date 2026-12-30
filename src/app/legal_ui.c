#include "app_state.h"
#include "legal_content.h"

/*
 * In-app legal & policy center. Everything here is rendered from data compiled
 * into Ember (legal_content.c), so privacy, terms, and child-safety policies
 * remain readable offline and never depend on the public website or a browser.
 */

#define LEGAL_LABEL_MAX_BYTES 95
#define LEGAL_LOADING_MS 350
#define LEGAL_END_SLACK_DP 24

AromaNode *s_legal_sheet = NULL;
static AromaNode *s_legal_nav = NULL;
static AromaNode *s_legal_scroll = NULL;
static AromaNode *s_legal_tabs[LEGAL_DOC_COUNT];
static LegalDocumentId s_legal_doc = LEGAL_DOC_TERMS;
static AromaNode *s_legal_loading = NULL;
static uint64_t s_legal_load_since = 0; /* non-zero while loading */
static int s_legal_view_height = 0;
static bool s_terms_read = false;
static AromaNode *s_legal_chunk = NULL;

static AromaNode *legal_box(AromaNode *parent)
{
    return list_box(parent, &s_legal_chunk, sheet_content_width(), 1);
}

typedef void (*LegalLineFn)(void *ctx, const char *line);

typedef struct {
    int count;
} LegalCountCtx;

typedef struct {
    AromaNode *parent;
    int x;
    int y;
    int line_height;
    AromaLabelStyle style;
    AromaFont *font;
    uint32_t color;
} LegalAddCtx;

static float legal_style_scale(AromaLabelStyle style)
{
    switch (style) {
    case LABEL_STYLE_LABEL_LARGE:
        return 1.0f;
    case LABEL_STYLE_LABEL_MEDIUM:
        return 0.9f;
    case LABEL_STYLE_LABEL_SMALL:
    default:
        return 0.8f;
    }
}

static bool legal_is_space(char c)
{
    return c == ' ' || c == '\n' || c == '\r' || c == '\t';
}

static size_t legal_utf8_step(const char *s)
{
    unsigned char c = (unsigned char)s[0];
    if ((c & 0xE0) == 0xC0 && s[1] &&
        (((unsigned char)s[1] & 0xC0) == 0x80))
        return 2;
    if ((c & 0xF0) == 0xE0 && s[1] && s[2] &&
        (((unsigned char)s[1] & 0xC0) == 0x80) &&
        (((unsigned char)s[2] & 0xC0) == 0x80))
        return 3;
    if ((c & 0xF8) == 0xF0 && s[1] && s[2] && s[3] &&
        (((unsigned char)s[1] & 0xC0) == 0x80) &&
        (((unsigned char)s[2] & 0xC0) == 0x80) &&
        (((unsigned char)s[3] & 0xC0) == 0x80))
        return 4;
    return 1;
}

static size_t legal_word_length(const char *p)
{
    size_t n = 0;
    while (p[n] && !legal_is_space(p[n]))
        ++n;
    return n;
}

static void legal_wrap_lines(const char *text, int max_width, AromaFont *font,
                             float scale, LegalLineFn on_line, void *ctx)
{
    if (!text || !font || !on_line)
        return;
    if (max_width < 40)
        max_width = 40;

    char line[LEGAL_LABEL_MAX_BYTES + 1];
    line[0] = '\0';
    size_t len = 0;
    const char *p = text;

    while (*p) {
        while (*p && legal_is_space(*p))
            ++p;
        if (!*p)
            break;

        size_t word = legal_word_length(p);
        bool need_space = len > 0;
        size_t base = len + (need_space ? 1 : 0);
        bool fits = base + word <= LEGAL_LABEL_MAX_BYTES;
        if (fits) {
            char candidate[LEGAL_LABEL_MAX_BYTES + 1];
            memcpy(candidate, line, len);
            if (need_space)
                candidate[len] = ' ';
            memcpy(candidate + base, p, word);
            candidate[base + word] = '\0';
            if (font_width_dp(font, candidate, scale) <= max_width) {
                memcpy(line, candidate, base + word + 1);
                len = base + word;
                p += word;
                continue;
            }
        }

        if (len > 0) {
            on_line(ctx, line);
            line[0] = '\0';
            len = 0;
            continue;
        }

        /* A single word is wider than the line or label buffer: split it at
           a UTF-8 character boundary so no content is dropped. */
        size_t take = 0;
        while (p[take]) {
            size_t step = legal_utf8_step(p + take);
            if (take + step > LEGAL_LABEL_MAX_BYTES)
                break;
            char probe[LEGAL_LABEL_MAX_BYTES + 1];
            memcpy(probe, p, take + step);
            probe[take + step] = '\0';
            if (take > 0 && font_width_dp(font, probe, scale) > max_width)
                break;
            take += step;
        }
        if (take == 0) {
            take = legal_utf8_step(p);
            if (take > LEGAL_LABEL_MAX_BYTES)
                take = 1;
        }
        memcpy(line, p, take);
        line[take] = '\0';
        p += take;
        if (take < word || !*p) {
            on_line(ctx, line);
            line[0] = '\0';
            len = 0;
        } else {
            len = take;
        }
    }
    if (len > 0)
        on_line(ctx, line);
}

static void legal_count_line(void *ctx, const char *line)
{
    (void)line;
    ((LegalCountCtx *)ctx)->count++;
}

static int legal_measure_lines(const char *text, int width, AromaFont *font,
                               float scale)
{
    LegalCountCtx ctx = {0};
    legal_wrap_lines(text, width, font, scale, legal_count_line, &ctx);
    return ctx.count > 0 ? ctx.count : 1;
}

static void legal_add_line(void *ctx, const char *line)
{
    LegalAddCtx *add = (LegalAddCtx *)ctx;
    add_label(legal_box(add->parent), line, add->x, add->y, add->style, add->font,
              add->color);
    add->y += add->line_height;
}

static int legal_add_wrapped(AromaNode *parent, const char *text, int x,
                             int y, int width, AromaFont *font,
                             AromaLabelStyle style, uint32_t color,
                             int line_height)
{
    LegalAddCtx ctx = {parent, x, y, line_height, style, font, color};
    legal_wrap_lines(text, width, font, legal_style_scale(style),
                     legal_add_line, &ctx);
    return ctx.y;
}

static int legal_add_callout(AromaNode *parent, const char *text, int y,
                             int width)
{
    int inner_w = width - 24;
    int line_h = 22;
    int lines = legal_measure_lines(text, inner_w, g.body_font, 0.9f);
    int box_h = lines * line_h + 14;
    add_card(legal_box(parent), 0, y, width, box_h, COLOR_SURFACE_HIGH, 12.0f);
    (void)legal_add_wrapped(parent, text, 12, y + 7, inner_w, g.body_font,
                            LABEL_STYLE_LABEL_MEDIUM, COLOR_TEXT, line_h);
    return y + box_h;
}

static int legal_render_blocks(AromaNode *parent, int width,
                               const LegalDocument *doc)
{
    int content_w = width - 12;
    if (content_w < 160)
        content_w = width > 4 ? width - 4 : width;
    int y = 4;
    s_legal_chunk = NULL;
    for (size_t i = 0; i < doc->block_count; ++i) {
        const LegalBlock *block = &doc->blocks[i];
        if (!block->text || !block->text[0])
            continue;
        switch (block->kind) {
        case LEGAL_BLOCK_HEADING:
            if (y > 4)
                y += 12;
            y = legal_add_wrapped(parent, block->text, 0, y, content_w,
                                  g.body_font, LABEL_STYLE_LABEL_LARGE,
                                  COLOR_PRIMARY, 24);
            y += 4;
            break;
        case LEGAL_BLOCK_SUBHEADING:
            if (y > 4)
                y += 8;
            y = legal_add_wrapped(parent, block->text, 0, y, content_w,
                                  g.small_font, LABEL_STYLE_LABEL_MEDIUM,
                                  COLOR_PRIMARY, 20);
            y += 2;
            break;
        case LEGAL_BLOCK_BULLET: {
            int first_y = y;
            y = legal_add_wrapped(parent, block->text, 14, y, content_w - 14,
                                  g.body_font, LABEL_STYLE_LABEL_MEDIUM,
                                  COLOR_TEXT, 22);
            add_label(legal_box(parent), "\xE2\x80\xA2", 2, first_y,
                      LABEL_STYLE_LABEL_MEDIUM, g.body_font, COLOR_PRIMARY);
            y += 6;
            break;
        }
        case LEGAL_BLOCK_META:
            y = legal_add_wrapped(parent, block->text, 0, y, content_w,
                                  g.small_font, LABEL_STYLE_LABEL_SMALL,
                                  COLOR_MUTED, 18);
            y += 8;
            break;
        case LEGAL_BLOCK_CALLOUT:
            if (y > 4)
                y += 4;
            y = legal_add_callout(parent, block->text, y, content_w);
            y += 12;
            break;
        case LEGAL_BLOCK_NOTE:
            if (y > 4)
                y += 4;
            y = legal_add_wrapped(parent, block->text, 0, y, content_w,
                                  g.small_font, LABEL_STYLE_LABEL_SMALL,
                                  COLOR_MUTED, 18);
            y += 8;
            break;
        case LEGAL_BLOCK_PARAGRAPH:
        default:
            y = legal_add_wrapped(parent, block->text, 0, y, content_w,
                                  g.body_font, LABEL_STYLE_LABEL_MEDIUM,
                                  COLOR_TEXT, 22);
            y += 10;
            break;
        }
    }
    return y + 16;
}

static void display_legal_document(LegalDocumentId id);

static bool on_legal_tab(AromaNode *node, void *user_data)
{
    (void)node;
    display_legal_document((LegalDocumentId)(intptr_t)user_data);
    return true;
}

static void display_legal_document(LegalDocumentId id)
{
    const LegalDocument *doc = legal_document_get(id);
    if (!doc || !s_legal_sheet || !s_legal_scroll)
        return;
    s_legal_doc = id;
    aroma_bottom_sheet_set_title(s_legal_sheet, doc->title);
    aroma_bottom_sheet_set_message(s_legal_sheet, doc->subtitle);
    for (int i = 0; i < LEGAL_DOC_COUNT; ++i) {
        if (s_legal_tabs[i])
            set_button_type(s_legal_tabs[i],
                            i == (int)id ? BUTTON_TYPE_FILLED
                                         : BUTTON_TYPE_TEXT);
    }
    /* Show the spinner now; legal_tick() lays the text out after it has had
       time to be drawn. */
    aroma_node_remove_all_children(s_legal_scroll);
    aroma_container_set_content_size(s_legal_scroll, dp(sheet_content_width()),
                                     dp(s_legal_view_height));
    aroma_container_set_scroll(s_legal_scroll, 0, 0);
    s_legal_load_since = monotonic_ms();
    if (s_legal_loading)
        aroma_node_set_hidden(s_legal_loading, false);
    aroma_ui_request_redraw(NULL);
}

static void render_legal_document(void)
{
    const LegalDocument *doc = legal_document_get(s_legal_doc);
    s_legal_load_since = 0;
    if (s_legal_loading)
        aroma_node_set_hidden(s_legal_loading, true);
    if (!doc)
        return;
    int width = sheet_content_width();
    int content_height = legal_render_blocks(s_legal_scroll, width, doc);
    aroma_container_set_content_size(s_legal_scroll, dp(width),
                                     dp(content_height));
    aroma_container_set_scroll(s_legal_scroll, 0, 0);
    aroma_ui_request_redraw(NULL);
}

static bool legal_ensure_sheet(void)
{
    if (s_legal_sheet)
        return true;
    s_legal_sheet = make_sheet("Privacy Policy", "", g.screen_height, "Close");
    if (!s_legal_sheet)
        return false;
    AromaNode *area = aroma_bottom_sheet_get_content_area(s_legal_sheet);
    if (!area)
        return false;
    int w = sheet_content_width();
    int visible_h = g.screen_height - 212;
    if (visible_h < 180)
        visible_h = 180;
    s_legal_nav = aroma_container_create(area, 0, 0, w, 44);
    s_legal_scroll = aroma_container_create(area, 0, 48, w,
                                            visible_h > 48 ? visible_h - 48 : 132);
    if (!s_legal_nav || !s_legal_scroll)
        return false;
    make_scrollable(s_legal_scroll);
    s_legal_view_height = visible_h > 48 ? visible_h - 48 : 132;
    s_legal_loading = aroma_loading_create(area, w / 2 - 24,
                                           48 + s_legal_view_height / 2 - 24,
                                           24, 4, COLOR_PRIMARY);
    if (s_legal_loading)
        aroma_node_set_hidden(s_legal_loading, true);
    static const char *const labels[LEGAL_DOC_COUNT] = {
        "Terms", "Privacy", "Child safety"};
    int gap = 6;
    int button_w = (w - gap * (LEGAL_DOC_COUNT - 1)) / LEGAL_DOC_COUNT;
    for (int i = 0; i < LEGAL_DOC_COUNT; ++i) {
        AromaNode *tab = add_button(s_legal_nav, labels[i],
                                    i * (button_w + gap), 0, button_w, 38,
                                    on_legal_tab,
                                    (void *)(intptr_t)i, BUTTON_TYPE_TEXT);
        if (tab) {
            set_button_font_keep_size(tab, g.small_font);
            s_legal_tabs[i] = tab;
        }
    }
    return true;
}

static void open_legal_document(LegalDocumentId id)
{
    if (!legal_ensure_sheet())
        return;
    open_sheet(s_legal_sheet);
    display_legal_document(id);
}

bool legal_terms_read(void)
{
    return s_terms_read;
}

void legal_reset_terms_read(void)
{
    s_terms_read = false;
}

/* Called once per frame from the main loop. */
void legal_tick(void)
{
    /* The box cannot be ticked before the Terms have been read. */
    if (!s_terms_read && g.terms_checkbox &&
        aroma_checkbox_is_checked(g.terms_checkbox)) {
        aroma_checkbox_set_checked(g.terms_checkbox, false);
        set_auth_status("Read the Terms to the end first.", true);
        open_community_guidelines_sheet();
        return;
    }
    if (!s_legal_sheet || !aroma_bottom_sheet_is_open(s_legal_sheet))
        return;
    if (s_legal_load_since) {
        if (monotonic_ms() - s_legal_load_since >= LEGAL_LOADING_MS)
            render_legal_document();
        else if (s_legal_loading)
            aroma_node_invalidate(s_legal_loading);
        aroma_ui_request_redraw(NULL);
        return;
    }
    if (s_terms_read || s_legal_doc != LEGAL_DOC_TERMS)
        return;
    int y = 0, height = 0;
    aroma_container_get_scroll(s_legal_scroll, NULL, &y);
    aroma_container_get_content_size(s_legal_scroll, NULL, &height);
    if (height > 0 &&
        y >= height - dp(s_legal_view_height) - dp(LEGAL_END_SLACK_DP)) {
        s_terms_read = true;
        set_auth_status("", false);
    }
}

void open_privacy_policy_sheet(void)
{
    open_legal_document(LEGAL_DOC_PRIVACY);
}

void open_community_guidelines_sheet(void)
{
    open_legal_document(LEGAL_DOC_TERMS);
}

void open_child_safety_sheet(void)
{
    open_legal_document(LEGAL_DOC_CHILD_SAFETY);
}

bool on_open_privacy_policy(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    open_privacy_policy_sheet();
    return true;
}

bool on_open_community_guidelines(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    open_community_guidelines_sheet();
    return true;
}

bool on_open_child_safety(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    open_child_safety_sheet();
    return true;
}
