#define APP_THEME_IMPL
#include "app_state.h"

const Palette PALETTES[] = {
    {"Ember", 0xFF000000, 0xFF532200, 0xFF120D0B, 0xFF140F0D, 0xFF19120E, 0xFF261E1A, 0xFF312823, 0xFF3A302B, 0xFFFFB68C, 0xFFFFDBC9, 0xFF763300, 0xFFFFDBC8, 0xFFEDE0DA, 0xFFD7C2B8, 0xFF6DD58C, 0xFFA08D84, 0xFFF2B8B5, 0xFF601410, 0xFFFFF2B8, 0xFFE6BEAB, 0xFF52443C},
    {"Tide", 0xFF050B12, 0xFF00344F, 0xFF0A141F, 0xFF0C1824, 0xFF101D2A, 0xFF1A2A3A, 0xFF23374A, 0xFF2E4356, 0xFF8CCDFF, 0xFFCBE6FF, 0xFF004B70, 0xFFCBE6FE, 0xFFDFE8F1, 0xFFB5C6D6, 0xFF6DD58C, 0xFF7F93A6, 0xFFF2B8B5, 0xFF601410, 0xFFFFF2B8, 0xFFB5CAE0, 0xFF3A5064},
    {"Moss", 0xFF070B07, 0xFF10380F, 0xFF0E150D, 0xFF111910, 0xFF151E14, 0xFF202B1E, 0xFF2A3727, 0xFF354332, 0xFFA6D693, 0xFFC1F3AD, 0xFF2A5022, 0xFFC1F3AC, 0xFFE2E8DC, 0xFFC0CBB9, 0xFF6DD58C, 0xFF8A9684, 0xFFF2B8B5, 0xFF601410, 0xFFFFF2B8, 0xFFBCCBB1, 0xFF434F3F},
};
const int PALETTE_COUNT = (int)(sizeof(PALETTES) / sizeof(PALETTES[0]));
int s_palette;
AromaNode *s_paint_root;
AromaNode *s_theme_buttons[3];
AromaNode *s_theme_segments;

typedef struct { uint64_t id; int kind; uint32_t a, b; bool alive; } Paint;
static Paint *s_paint;
static size_t s_paint_count, s_paint_cap;

static Paint *find_paint(uint64_t id)
{
    size_t lo = 0, hi = s_paint_count;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (s_paint[mid].id < id) lo = mid + 1; else hi = mid;
    }
    return lo < s_paint_count && s_paint[lo].id == id ? &s_paint[lo] : NULL;
}

static void mark_alive(AromaNode *n)
{
    Paint *p = find_paint(n->node_id);
    if (p) p->alive = true;
    for (uint64_t i = 0; i < n->child_count; ++i)
        if (n->child_nodes[i]) mark_alive(n->child_nodes[i]);
}


static void prune_paint(void)
{
    size_t kept = 0;
    if (!s_paint_root) return;
    for (size_t i = 0; i < s_paint_count; ++i) s_paint[i].alive = false;
    mark_alive(s_paint_root);
    for (size_t i = 0; i < s_paint_count; ++i)
        if (s_paint[i].alive) s_paint[kept++] = s_paint[i];
    s_paint_count = kept;
}

static void remember(AromaNode *n, int kind, uint32_t a, uint32_t b)
{
    if (!n) return;
    Paint *p = find_paint(n->node_id);
    if (!p) {
        if (s_paint_count == s_paint_cap) {
            prune_paint();
            if (s_paint_count >= s_paint_cap / 2) {
                size_t cap = s_paint_cap ? s_paint_cap * 2 : 1024;
                Paint *q = realloc(s_paint, cap * sizeof(*q));
                if (!q) return;
                s_paint = q;
                s_paint_cap = cap;
            }
        }
        size_t i = s_paint_count++;
        for (; i && s_paint[i - 1].id > n->node_id; --i)
            s_paint[i] = s_paint[i - 1];
        p = &s_paint[i];
        p->id = n->node_id;
    }
    p->kind = kind;
    p->a = a;
    p->b = b;
}

 void paint_label(AromaNode *n, uint32_t c)
{
    aroma_label_set_color(n, c);
    remember(n, PAINT_LABEL, c, 0);
}
 void paint_card(AromaNode *n, uint32_t bg, uint32_t border)
{
    aroma_card_set_colors(n, bg, border);
    remember(n, PAINT_CARD, bg, border);
}
 void paint_button(AromaNode *n, uint32_t idle, uint32_t hover,
                         uint32_t pressed, uint32_t text)
{
    aroma_button_set_colors(n, idle, hover, pressed, text);
    remember(n, PAINT_BUTTON, idle, text);
    Paint *p = n ? find_paint(n->node_id) : NULL;
    if (p && (pressed >> 24) == 1)
        p->kind = PAINT_BUTTON + 1;
}
#define aroma_label_set_color paint_label
#define aroma_card_set_colors paint_card
#define aroma_button_set_colors paint_button

static uint32_t remap(uint32_t c, const Palette *from, const Palette *to)
{
    const uint32_t *f = &from->canvas, *t = &to->canvas;
    size_t n = (sizeof(Palette) - offsetof(Palette, canvas)) / sizeof(uint32_t);
    for (size_t i = 0; c && i < n; ++i)
        if (f[i] == c) return t[i];
    return c;
}

static void repaint(AromaNode *n, const Palette *from, const Palette *to)
{
    Paint *p = find_paint(n->node_id);
    if (p) {
        uint32_t a = remap(p->a, from, to), b = remap(p->b, from, to);
        if (p->kind == PAINT_LABEL)
            aroma_label_set_color(n, a);
        else if (p->kind == PAINT_CARD)
            aroma_card_set_colors(n, a, b);
        else
            aroma_button_set_colors(n, a, a, p->kind == PAINT_BUTTON ? a
                                    : (a & 0x00FFFFFFu) | 0x01000000u, b);
    }
    aroma_node_invalidate(n);
    for (uint64_t i = 0; i < n->child_count; ++i)
        if (n->child_nodes[i]) repaint(n->child_nodes[i], from, to);
}

static bool theme_path(char *out, size_t size)
{
    const char *home = getenv("HOME");
#ifdef _WIN32
    if (!home || !*home)
        home = getenv("USERPROFILE");
#endif
    return home && *home &&
           snprintf(out, size, "%s/.ember-theme", home) < (int)size;
}

 void load_theme(void)
{
    char path[512], name[32] = "";
    if (!theme_path(path, sizeof(path)))
        return;
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    if (fgets(name, sizeof(name), f))
        name[strcspn(name, "\r\n")] = '\0';
    fclose(f);
    for (int i = 0; i < PALETTE_COUNT; ++i)
        if (!strcmp(name, PALETTES[i].name))
            s_palette = i;
}

 void apply_theme(void)
{
    AromaTheme theme = aroma_theme_create_dark();

    theme.colors.primary = COLOR_PRIMARY;
    theme.colors.primary_dark = COLOR_PRIMARY_DARK;
    theme.colors.primary_light = COLOR_PRIMARY_CONTAINER;
    theme.colors.secondary = COLOR_SECONDARY;
    theme.colors.background = COLOR_CANVAS;
    theme.colors.surface = COLOR_SURFACE;
    theme.colors.text_primary = COLOR_TEXT;
    theme.colors.text_secondary = COLOR_MUTED;
    theme.colors.border = COLOR_SURFACE_OUTLINE;
    theme.colors.error = COLOR_ERROR;
    theme.spacing.border_radius = 20;
    theme.spacing.border_width = 1;
    theme.typography.font_size = 14;
    theme.typography.line_height = 20;
    theme.typography.font_color = COLOR_TEXT;
    aroma_ui_set_theme(&theme);
}

 void refresh_theme_buttons(void)
{
    for (int i = 0; i < PALETTE_COUNT; ++i) {
        const Palette *p = &PALETTES[i];
        set_button_colors(s_theme_buttons[i],
                          i == s_palette ? p->primary : p->high,
                          i == s_palette ? p->on_primary : p->primary);
    }
    if (s_theme_segments)
        aroma_segmented_set_selected(s_theme_segments, s_palette);
}

 bool on_theme_pick(AromaNode *node, void *user_data)
{
    (void)node;
    int pick = (int)(intptr_t)user_data;
    if (pick == s_palette)
        return true;
    const Palette *old = &PALETTES[s_palette];
    s_palette = pick;
    apply_theme();
    if (s_paint_root) {
        prune_paint();
        repaint(s_paint_root, old, &PALETTES[pick]);
    }
    refresh_theme_buttons();
    aroma_ui_request_redraw(NULL);
    char path[512];
    if (theme_path(path, sizeof(path))) {
        FILE *f = fopen(path, "w");
        if (f) {
            fputs(PALETTES[pick].name, f);
            fclose(f);
        }
    }
    return true;
}

 void on_theme_select(AromaNode *node, int index, void *user_data)
{
    (void)node;
    (void)user_data;
    if (index >= 0 && index < PALETTE_COUNT)
        (void)on_theme_pick(NULL, (void *)(intptr_t)index);
}
