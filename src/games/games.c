#include "app_state.h"
#include "games.h"
#include "chess_engine.h"

#define TTT_PREFIX "[GAME:TTT:"
#define CHESS_PREFIX "[GAME:CHESS:"
#define CANVAS_PX 384
#define BOARD_MARGIN 20
#define CHESS_START_MS (5 * 60 * 1000)

static struct {
    AromaNode *overlay;
    AromaNode *title;
    AromaNode *status;
    AromaNode *score_label;
    AromaNode *clock_w_label;
    AromaNode *clock_b_label;
    AromaNode *canvas;
    uint8_t *fb;
    GameKind kind;
    int channel_id;
    int game_id;
    int scored_ttt_id;
    int scored_chess_id;
    int ttt_x, ttt_o, ttt_d;
    int chess_w, chess_b, chess_d;
    char ttt[10];
    char ttt_turn;
    char ttt_state;
    char my_ttt_side;
    ChessPos pos;
    char my_chess_side;
    int chess_sel;
    int w_ms;
    int b_ms;
    uint64_t last_tick_ms;
    bool peer_joined;
    bool open;
} s_game;

static bool is_white_piece(char p) { return p >= 'A' && p <= 'Z'; }
static bool is_black_piece(char p) { return p >= 'a' && p <= 'z'; }
static bool is_side_piece(char p, char side)
{
    return side == 'w' ? is_white_piece(p) : is_black_piece(p);
}

static char piece_lower(char p)
{
    return (p >= 'A' && p <= 'Z') ? (char)(p - 'A' + 'a') : p;
}

static char ttt_eval(const char b[9], int win_line[3])
{
    static const int lines[8][3] = {
        {0, 1, 2}, {3, 4, 5}, {6, 7, 8},
        {0, 3, 6}, {1, 4, 7}, {2, 5, 8},
        {0, 4, 8}, {2, 4, 6}
    };
    for (int i = 0; i < 8; ++i) {
        char a = b[lines[i][0]];
        if ((a == 'X' || a == 'O') &&
            a == b[lines[i][1]] && a == b[lines[i][2]]) {
            if (win_line) {
                win_line[0] = lines[i][0];
                win_line[1] = lines[i][1];
                win_line[2] = lines[i][2];
            }
            return a;
        }
    }
    for (int i = 0; i < 9; ++i)
        if (b[i] == '.')
            return 'P';
    return 'D';
}

static inline void px_blend(int x, int y, uint32_t col, uint8_t alpha)
{
    if (x < 0 || y < 0 || x >= CANVAS_PX || y >= CANVAS_PX || alpha == 0)
        return;
    uint8_t *d = s_game.fb + ((size_t)y * CANVAS_PX + x) * 4;
    uint8_t sr = (uint8_t)((col >> 16) & 255);
    uint8_t sg = (uint8_t)((col >> 8) & 255);
    uint8_t sb = (uint8_t)(col & 255);
    if (alpha == 255) {
        d[0] = sr; d[1] = sg; d[2] = sb; d[3] = 255;
    } else {
        uint8_t inv = (uint8_t)(255 - alpha);
        d[0] = (uint8_t)((sr * alpha + d[0] * inv) / 255);
        d[1] = (uint8_t)((sg * alpha + d[1] * inv) / 255);
        d[2] = (uint8_t)((sb * alpha + d[2] * inv) / 255);
        d[3] = 255;
    }
}

static void fill_rect(int x, int y, int w, int h, uint32_t col)
{
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w > CANVAS_PX ? CANVAS_PX : x + w;
    int y1 = y + h > CANVAS_PX ? CANVAS_PX : y + h;
    uint8_t r = (uint8_t)((col >> 16) & 255);
    uint8_t g8 = (uint8_t)((col >> 8) & 255);
    uint8_t b = (uint8_t)(col & 255);
    for (int py = y0; py < y1; ++py) {
        uint8_t *row = s_game.fb + ((size_t)py * CANVAS_PX + x0) * 4;
        for (int px = x0; px < x1; ++px) {
            row[0] = r; row[1] = g8; row[2] = b; row[3] = 255;
            row += 4;
        }
    }
}

static void fill_circle(float cx, float cy, float r, uint32_t col, uint8_t alpha)
{
    int x0 = (int)(cx - r - 1.0f);
    int x1 = (int)(cx + r + 1.0f);
    int y0 = (int)(cy - r - 1.0f);
    int y1 = (int)(cy + r + 1.0f);
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            float dx = (float)x - cx;
            float dy = (float)y - cy;
            float d = sqrtf(dx * dx + dy * dy);
            if (d <= r - 0.5f)
                px_blend(x, y, col, alpha);
            else if (d < r + 0.5f)
                px_blend(x, y, col, (uint8_t)(alpha * (r + 0.5f - d)));
        }
    }
}

static void draw_line(float x0, float y0, float x1, float y1, float thick, uint32_t col)
{
    float dx = x1 - x0, dy = y1 - y0;
    float len2 = dx * dx + dy * dy;
    float hr = thick * 0.5f;
    int bx0 = (int)(fminf(x0, x1) - hr - 1.0f);
    int bx1 = (int)(fmaxf(x0, x1) + hr + 1.0f);
    int by0 = (int)(fminf(y0, y1) - hr - 1.0f);
    int by1 = (int)(fmaxf(y0, y1) + hr + 1.0f);
    for (int y = by0; y <= by1; ++y) {
        for (int x = bx0; x <= bx1; ++x) {
            float t = len2 > 0.0f ? (((float)x - x0) * dx + ((float)y - y0) * dy) / len2 : 0.0f;
            if (t < 0.0f) t = 0.0f;
            else if (t > 1.0f) t = 1.0f;
            float px = x0 + t * dx, py = y0 + t * dy;
            float d = sqrtf(((float)x - px) * ((float)x - px) + ((float)y - py) * ((float)y - py));
            if (d <= hr - 0.5f)
                px_blend(x, y, col, 255);
            else if (d < hr + 0.5f)
                px_blend(x, y, col, (uint8_t)(255.0f * (hr + 0.5f - d)));
        }
    }
}

static void draw_ring(float cx, float cy, float r, float thick, uint32_t col)
{
    float hr = thick * 0.5f;
    int x0 = (int)(cx - r - hr - 1.0f);
    int x1 = (int)(cx + r + hr + 1.0f);
    int y0 = (int)(cy - r - hr - 1.0f);
    int y1 = (int)(cy + r + hr + 1.0f);
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            float d = fabsf(sqrtf(((float)x - cx) * ((float)x - cx) + ((float)y - cy) * ((float)y - cy)) - r);
            if (d <= hr - 0.5f)
                px_blend(x, y, col, 255);
            else if (d < hr + 0.5f)
                px_blend(x, y, col, (uint8_t)(255.0f * (hr + 0.5f - d)));
        }
    }
}

static void draw_glyph5x7(int ox, int oy, int scale, char ch, uint32_t col)
{
    static const uint8_t glyphs[16][7] = {
        {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11},
        {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E},
        {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E},
        {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C},
        {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F},
        {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10},
        {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F},
        {0x11,0x11,0x11,0x1F,0x11,0x11,0x11},
        {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E},
        {0x0E,0x11,0x01,0x06,0x08,0x10,0x1F},
        {0x1E,0x01,0x01,0x0E,0x01,0x01,0x1E},
        {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02},
        {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E},
        {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E},
        {0x1F,0x01,0x02,0x04,0x08,0x08,0x08},
        {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}
    };
    int idx = -1;
    if (ch >= 'a' && ch <= 'h') idx = ch - 'a';
    else if (ch >= '1' && ch <= '8') idx = 8 + (ch - '1');
    if (idx < 0)
        return;
    for (int r = 0; r < 7; ++r) {
        for (int c = 0; c < 5; ++c) {
            if ((glyphs[idx][r] >> (4 - c)) & 1)
                fill_rect(ox + c * scale, oy + r * scale, scale, scale, col);
        }
    }
}

static void draw_chess_piece(int sx, int sy, int sq, char piece)
{
    bool white = is_white_piece(piece);
    uint32_t fill = white ? 0xFFF5EFE6u : 0xFF231F1Du;
    uint32_t rim = white ? 0xFF2A2420u : 0xFFD8CFC4u;
    char lp = piece_lower(piece);
    float cx = (float)sx + (float)sq * 0.5f;
    float base_y = (float)sy + (float)sq * 0.84f;
    float s = (float)sq / 48.0f;

    fill_rect((int)(cx - 15 * s), (int)(base_y - 5 * s), (int)(30 * s), (int)(6 * s), rim);
    fill_rect((int)(cx - 14 * s), (int)(base_y - 4 * s), (int)(28 * s), (int)(4 * s), fill);

    if (lp == 'p') {
        fill_rect((int)(cx - 10 * s), (int)(base_y - 12 * s), (int)(20 * s), (int)(8 * s), rim);
        fill_rect((int)(cx - 8 * s), (int)(base_y - 11 * s), (int)(16 * s), (int)(7 * s), fill);
        fill_circle(cx, base_y - 17 * s, 7 * s, rim, 255);
        fill_circle(cx, base_y - 17 * s, 5.5f * s, fill, 255);
        fill_circle(cx, base_y - 27 * s, 6.5f * s, rim, 255);
        fill_circle(cx, base_y - 27 * s, 5.0f * s, fill, 255);
    } else if (lp == 'r') {
        fill_rect((int)(cx - 11 * s), (int)(base_y - 26 * s), (int)(22 * s), (int)(22 * s), rim);
        fill_rect((int)(cx - 9 * s), (int)(base_y - 24 * s), (int)(18 * s), (int)(19 * s), fill);
        fill_rect((int)(cx - 14 * s), (int)(base_y - 32 * s), (int)(28 * s), (int)(7 * s), rim);
        fill_rect((int)(cx - 12 * s), (int)(base_y - 30 * s), (int)(24 * s), (int)(5 * s), fill);
        fill_rect((int)(cx - 13 * s), (int)(base_y - 37 * s), (int)(6 * s), (int)(6 * s), fill);
        fill_rect((int)(cx - 3 * s), (int)(base_y - 37 * s), (int)(6 * s), (int)(6 * s), fill);
        fill_rect((int)(cx + 7 * s), (int)(base_y - 37 * s), (int)(6 * s), (int)(6 * s), fill);
    } else if (lp == 'n') {
        fill_rect((int)(cx - 10 * s), (int)(base_y - 18 * s), (int)(20 * s), (int)(14 * s), rim);
        fill_rect((int)(cx - 8 * s), (int)(base_y - 17 * s), (int)(16 * s), (int)(12 * s), fill);
        draw_line(cx - 2 * s, base_y - 14 * s, cx - 5 * s, base_y - 31 * s, 14 * s, rim);
        draw_line(cx - 2 * s, base_y - 14 * s, cx - 5 * s, base_y - 31 * s, 10 * s, fill);
        draw_line(cx - 4 * s, base_y - 30 * s, cx + 10 * s, base_y - 24 * s, 11 * s, rim);
        draw_line(cx - 4 * s, base_y - 30 * s, cx + 10 * s, base_y - 24 * s, 7.5f * s, fill);
        fill_circle(cx + 2 * s, base_y - 28 * s, 1.8f * s, rim, 255);
    } else if (lp == 'b') {
        fill_rect((int)(cx - 9 * s), (int)(base_y - 20 * s), (int)(18 * s), (int)(15 * s), rim);
        fill_rect((int)(cx - 7 * s), (int)(base_y - 19 * s), (int)(14 * s), (int)(13 * s), fill);
        fill_circle(cx, base_y - 24 * s, 9.5f * s, rim, 255);
        fill_circle(cx, base_y - 24 * s, 7.8f * s, fill, 255);
        fill_circle(cx, base_y - 35 * s, 3.2f * s, rim, 255);
        fill_circle(cx, base_y - 35 * s, 2.0f * s, fill, 255);
        draw_line(cx - 3 * s, base_y - 22 * s, cx + 4 * s, base_y - 28 * s, 2.0f * s, rim);
    } else if (lp == 'q') {
        fill_rect((int)(cx - 11 * s), (int)(base_y - 22 * s), (int)(22 * s), (int)(18 * s), rim);
        fill_rect((int)(cx - 9 * s), (int)(base_y - 20 * s), (int)(18 * s), (int)(15 * s), fill);
        draw_line(cx - 8 * s, base_y - 20 * s, cx - 13 * s, base_y - 33 * s, 5.5f * s, rim);
        draw_line(cx - 8 * s, base_y - 20 * s, cx - 13 * s, base_y - 33 * s, 3.5f * s, fill);
        draw_line(cx, base_y - 20 * s, cx, base_y - 35 * s, 5.5f * s, rim);
        draw_line(cx, base_y - 20 * s, cx, base_y - 35 * s, 3.5f * s, fill);
        draw_line(cx + 8 * s, base_y - 20 * s, cx + 13 * s, base_y - 33 * s, 5.5f * s, rim);
        draw_line(cx + 8 * s, base_y - 20 * s, cx + 13 * s, base_y - 33 * s, 3.5f * s, fill);
        fill_circle(cx - 13 * s, base_y - 34 * s, 3.0f * s, fill, 255);
        fill_circle(cx, base_y - 36 * s, 3.2f * s, fill, 255);
        fill_circle(cx + 13 * s, base_y - 34 * s, 3.0f * s, fill, 255);
    } else if (lp == 'k') {
        fill_rect((int)(cx - 11 * s), (int)(base_y - 22 * s), (int)(22 * s), (int)(18 * s), rim);
        fill_rect((int)(cx - 9 * s), (int)(base_y - 20 * s), (int)(18 * s), (int)(15 * s), fill);
        fill_circle(cx - 5 * s, base_y - 24 * s, 7.5f * s, rim, 255);
        fill_circle(cx + 5 * s, base_y - 24 * s, 7.5f * s, rim, 255);
        fill_circle(cx - 5 * s, base_y - 24 * s, 6.0f * s, fill, 255);
        fill_circle(cx + 5 * s, base_y - 24 * s, 6.0f * s, fill, 255);
        draw_line(cx, base_y - 30 * s, cx, base_y - 41 * s, 4.0f * s, rim);
        draw_line(cx - 5 * s, base_y - 36 * s, cx + 5 * s, base_y - 36 * s, 4.0f * s, rim);
        draw_line(cx, base_y - 31 * s, cx, base_y - 40 * s, 2.2f * s, fill);
        draw_line(cx - 4 * s, base_y - 36 * s, cx + 4 * s, base_y - 36 * s, 2.2f * s, fill);
    }
}

static void record_score_if_finished(void)
{
    if (s_game.kind == GAME_TTT && s_game.game_id > 0 &&
        s_game.game_id != s_game.scored_ttt_id &&
        (s_game.ttt_state == 'X' || s_game.ttt_state == 'O' || s_game.ttt_state == 'D')) {
        if (s_game.ttt_state == 'X') s_game.ttt_x++;
        else if (s_game.ttt_state == 'O') s_game.ttt_o++;
        else s_game.ttt_d++;
        s_game.scored_ttt_id = s_game.game_id;
    } else if (s_game.kind == GAME_CHESS && s_game.game_id > 0 &&
               s_game.game_id != s_game.scored_chess_id &&
               (s_game.pos.status == CHESS_STATUS_WHITE_WIN ||
                s_game.pos.status == CHESS_STATUS_BLACK_WIN ||
                s_game.pos.status == CHESS_STATUS_DRAW)) {
        if (s_game.pos.status == CHESS_STATUS_WHITE_WIN) s_game.chess_w++;
        else if (s_game.pos.status == CHESS_STATUS_BLACK_WIN) s_game.chess_b++;
        else s_game.chess_d++;
        s_game.scored_chess_id = s_game.game_id;
    }
}

static void format_clock(char *out, size_t sz, const char *who, int ms)
{
    if (ms < 0) ms = 0;
    int sec = (ms + 999) / 1000;
    snprintf(out, sz, "%s %02d:%02d", who, sec / 60, sec % 60);
}

static void update_clocks_and_score_ui(void)
{
    char buf[96];
    if (s_game.score_label) {
        if (s_game.kind == GAME_TTT)
            snprintf(buf, sizeof(buf), "You: %c  ·  Score  X:%d  O:%d  D:%d",
                     s_game.my_ttt_side ? s_game.my_ttt_side : '-',
                     s_game.ttt_x, s_game.ttt_o, s_game.ttt_d);
        else
            snprintf(buf, sizeof(buf), "You: %s  ·  Score  W:%d  B:%d  D:%d",
                     s_game.my_chess_side == 'w' ? "White"
                         : s_game.my_chess_side == 'b' ? "Black" : "-",
                     s_game.chess_w, s_game.chess_b, s_game.chess_d);
        aroma_label_set_text(s_game.score_label, buf);
    }
    bool show_clocks = s_game.kind == GAME_CHESS;
    if (s_game.clock_w_label) {
        aroma_node_set_hidden(s_game.clock_w_label, !show_clocks);
        if (show_clocks) {
            format_clock(buf, sizeof(buf), "W", s_game.w_ms);
            aroma_label_set_text(s_game.clock_w_label, buf);
            aroma_label_set_color(s_game.clock_w_label,
                                  (s_game.pos.turn == 'w' && s_game.peer_joined)
                                      ? COLOR_PRIMARY : COLOR_MUTED);
        }
    }
    if (s_game.clock_b_label) {
        aroma_node_set_hidden(s_game.clock_b_label, !show_clocks);
        if (show_clocks) {
            format_clock(buf, sizeof(buf), "B", s_game.b_ms);
            aroma_label_set_text(s_game.clock_b_label, buf);
            aroma_label_set_color(s_game.clock_b_label,
                                  (s_game.pos.turn == 'b' && s_game.peer_joined)
                                      ? COLOR_PRIMARY : COLOR_MUTED);
        }
    }
}

static void game_render(void)
{
    if (!s_game.overlay || !s_game.canvas || !s_game.fb)
        return;

    record_score_if_finished();
    update_clocks_and_score_ui();
    fill_rect(0, 0, CANVAS_PX, CANVAS_PX, COLOR_SURFACE);

    if (s_game.kind == GAME_TTT) {
        aroma_label_set_text(s_game.title, "Tic-Tac-Toe");
        int wl[3] = {-1, -1, -1};
        char eval = ttt_eval(s_game.ttt, wl);
        const char *st = !s_game.peer_joined ? "Waiting for opponent to join..."
                       : eval == 'X' ? "X wins!"
                       : eval == 'O' ? "O wins!"
                       : eval == 'D' ? "Draw!"
                       : s_game.ttt_turn == 'X' ? "X's turn" : "O's turn";
        aroma_label_set_text(s_game.status, st);

        int cell = CANVAS_PX / 3;
        draw_line((float)cell, 14, (float)cell, CANVAS_PX - 14, 6, COLOR_LINE);
        draw_line((float)(cell * 2), 14, (float)(cell * 2), CANVAS_PX - 14, 6, COLOR_LINE);
        draw_line(14, (float)cell, CANVAS_PX - 14, (float)cell, 6, COLOR_LINE);
        draw_line(14, (float)(cell * 2), CANVAS_PX - 14, (float)(cell * 2), 6, COLOR_LINE);

        for (int i = 0; i < 9; ++i) {
            int r = i / 3, c = i % 3;
            float cx = (float)(c * cell + cell / 2);
            float cy = (float)(r * cell + cell / 2);
            if (s_game.ttt[i] == 'X') {
                draw_line(cx - 32, cy - 32, cx + 32, cy + 32, 11, COLOR_PRIMARY);
                draw_line(cx + 32, cy - 32, cx - 32, cy + 32, 11, COLOR_PRIMARY);
            } else if (s_game.ttt[i] == 'O') {
                draw_ring(cx, cy, 34, 11, COLOR_SECONDARY);
            }
        }
        if (wl[0] >= 0) {
            float x0 = (float)((wl[0] % 3) * cell + cell / 2);
            float y0 = (float)((wl[0] / 3) * cell + cell / 2);
            float x1 = (float)((wl[2] % 3) * cell + cell / 2);
            float y1 = (float)((wl[2] / 3) * cell + cell / 2);
            draw_line(x0, y0, x1, y1, 8, COLOR_GREEN);
        }
    } else if (s_game.kind == GAME_CHESS) {
        aroma_label_set_text(s_game.title, "Chess");
        const char *st = !s_game.peer_joined ? "Waiting for opponent to join..."
                       : s_game.pos.status == CHESS_STATUS_WHITE_WIN
                           ? (s_game.b_ms <= 0 ? "Time out — White wins!" : "Checkmate — White wins!")
                       : s_game.pos.status == CHESS_STATUS_BLACK_WIN
                           ? (s_game.w_ms <= 0 ? "Time out — Black wins!" : "Checkmate — Black wins!")
                       : s_game.pos.status == CHESS_STATUS_DRAW ? "Draw!"
                       : s_game.pos.status == CHESS_STATUS_CHECK
                           ? (s_game.pos.turn == 'w' ? "Check! White to move" : "Check! Black to move")
                       : s_game.pos.turn == 'w' ? "White to move" : "Black to move";
        aroma_label_set_text(s_game.status, st);

        int board_px = CANVAS_PX - BOARD_MARGIN;
        int sq = board_px / 8;
        int ox = BOARD_MARGIN;
        int oy = 0;
        uint32_t light = 0xFFEDE0D4u;
        uint32_t dark = 0xFF8C6B53u;

        bool flip = s_game.my_chess_side == 'b';
        for (int i = 0; i < 64; ++i) {
            int r = i / 8, c = i % 8;
            int vr = flip ? 7 - r : r;
            int vc = flip ? 7 - c : c;
            int x = ox + vc * sq, y = oy + vr * sq;
            uint32_t bg = ((r + c) % 2 == 1) ? dark : light;
            if (s_game.chess_sel == i)
                bg = COLOR_PRIMARY;
            fill_rect(x, y, sq, sq, bg);
            if (s_game.pos.board[i] != '.')
                draw_chess_piece(x, y, sq, s_game.pos.board[i]);
            if (s_game.chess_sel >= 0 &&
                chess_pos_is_legal_move(&s_game.pos, s_game.chess_sel, i)) {
                if (s_game.pos.board[i] == '.')
                    fill_circle((float)x + sq * 0.5f, (float)y + sq * 0.5f, 6.5f, 0xFF202020u, 115);
                else
                    draw_ring((float)x + sq * 0.5f, (float)y + sq * 0.5f, sq * 0.43f, 4.0f, COLOR_GREEN);
            }
        }
        for (int vr = 0; vr < 8; ++vr) {
            int r = flip ? 7 - vr : vr;
            draw_glyph5x7(4, oy + vr * sq + sq / 2 - 7, 2, (char)('8' - r), COLOR_MUTED);
        }
        for (int vc = 0; vc < 8; ++vc) {
            int c = flip ? 7 - vc : vc;
            draw_glyph5x7(ox + vc * sq + sq / 2 - 5, oy + 8 * sq + 4, 2, (char)('a' + c), COLOR_MUTED);
        }
    }

    aroma_video_push_frame(s_game.canvas, s_game.fb, CANVAS_PX, CANVAS_PX);
    aroma_node_invalidate(s_game.canvas);
    aroma_ui_request_redraw(NULL);
}

static void game_post_payload(const char *payload)
{
    if (!g.backend.ready || g.active_channel < 0 || g.active_channel >= g.channel_count)
        return;
    if (p2p_transfer_progress(NULL, NULL, NULL, NULL))
        return;
    ChatChannel *ch = &g.channels[g.active_channel];
    cJSON *body = cJSON_CreateObject();
    if (!body)
        return;
    cJSON_AddStringToObject(body, "content", payload);
    char path[96];
    snprintf(path, sizeof(path), "/api/channels/%d/messages", ch->id);
    cJSON *res = p2p_request(&g.backend, "POST", path, body);
    cJSON_Delete(body);
    if (res) {
        cJSON_Delete(res);
        s_history.channel_id = 0;
        (void)backend_load_messages(g.active_channel, NULL);
    }
}

static void game_send_control(const char *action)
{
    char payload[96];
    if (s_game.kind == GAME_TTT)
        snprintf(payload, sizeof(payload), "%s%s:%d]", TTT_PREFIX, action, s_game.game_id);
    else if (s_game.kind == GAME_CHESS)
        snprintf(payload, sizeof(payload), "%s%s:%d]", CHESS_PREFIX, action, s_game.game_id);
    else
        return;
    game_post_payload(payload);
}

static void game_send_state(void)
{
    if (p2p_transfer_progress(NULL, NULL, NULL, NULL)) {
        set_status("Wait for file transfer to finish before playing.");
        return;
    }
    char payload[192];
    if (s_game.kind == GAME_TTT) {
        snprintf(payload, sizeof(payload), "%s%d:%c:%.9s:%c]",
                 TTT_PREFIX, s_game.game_id, s_game.ttt_turn,
                 s_game.ttt, s_game.ttt_state);
    } else if (s_game.kind == GAME_CHESS) {
        char castle[5];
        chess_pos_castle_str(&s_game.pos, castle);
        snprintf(payload, sizeof(payload), "%s%d:%c:%.64s:%s:%d:%d:%d:%d:%c]",
                 CHESS_PREFIX, s_game.game_id, s_game.pos.turn,
                 s_game.pos.board, castle, s_game.pos.ep, s_game.pos.halfmove,
                 s_game.w_ms, s_game.b_ms, (char)s_game.pos.status);
    } else {
        return;
    }
    game_post_payload(payload);
}

static void handle_board_tap(int abs_x, int abs_y)
{
    if (!s_game.open || !s_game.canvas)
        return;
    if (!s_game.peer_joined) {
        set_status("Waiting for opponent to join the game.");
        return;
    }
    if (p2p_transfer_progress(NULL, NULL, NULL, NULL)) {
        set_status("Wait for file transfer to finish before playing.");
        return;
    }
    AromaRect *rect = aroma_node_get_rect(s_game.canvas);
    if (!rect || rect->width <= 0 || rect->height <= 0)
        return;
    int lx = abs_x - rect->x;
    int ly = abs_y - rect->y;
    if (lx < 0 || ly < 0 || lx >= rect->width || ly >= rect->height)
        return;

    if (s_game.kind == GAME_TTT) {
        if (s_game.ttt_state != 'P')
            return;
        if (s_game.my_ttt_side && s_game.my_ttt_side != s_game.ttt_turn) {
            set_status("Wait for opponent's turn.");
            return;
        }
        int c = (lx * 3) / rect->width;
        int r = (ly * 3) / rect->height;
        int idx = r * 3 + c;
        if (idx < 0 || idx >= 9 || s_game.ttt[idx] != '.')
            return;
        s_game.ttt[idx] = s_game.ttt_turn;
        s_game.ttt_state = ttt_eval(s_game.ttt, NULL);
        if (s_game.ttt_state == 'P')
            s_game.ttt_turn = s_game.ttt_turn == 'X' ? 'O' : 'X';
        game_render();
        game_send_state();
    } else if (s_game.kind == GAME_CHESS) {
        if (s_game.pos.status != CHESS_STATUS_PLAYING &&
            s_game.pos.status != CHESS_STATUS_CHECK)
            return;
        if (s_game.my_chess_side && s_game.my_chess_side != s_game.pos.turn) {
            set_status("Wait for opponent's turn.");
            return;
        }
        int cx = (lx * CANVAS_PX) / rect->width;
        int cy = (ly * CANVAS_PX) / rect->height;
        int sq_px = (CANVAS_PX - BOARD_MARGIN) / 8;
        if (cx < BOARD_MARGIN || cy >= sq_px * 8)
            return;
        int vc = (cx - BOARD_MARGIN) / sq_px;
        int vr = cy / sq_px;
        if (vc < 0 || vc >= 8 || vr < 0 || vr >= 8)
            return;
        bool flip = s_game.my_chess_side == 'b';
        int c = flip ? 7 - vc : vc;
        int r = flip ? 7 - vr : vr;
        int sq = r * 8 + c;
        if (s_game.chess_sel < 0) {
            if (is_side_piece(s_game.pos.board[sq], s_game.pos.turn)) {
                s_game.chess_sel = sq;
                game_render();
            }
            return;
        }
        if (sq == s_game.chess_sel) {
            s_game.chess_sel = -1;
            game_render();
            return;
        }
        if (is_side_piece(s_game.pos.board[sq], s_game.pos.turn)) {
            s_game.chess_sel = sq;
            game_render();
            return;
        }
        if (chess_pos_make_move(&s_game.pos, s_game.chess_sel, sq, 'q')) {
            s_game.chess_sel = -1;
            s_game.last_tick_ms = monotonic_ms();
            game_render();
            game_send_state();
        }
    }
}

static bool on_canvas_event(AromaEvent *event, void *user_data)
{
    (void)user_data;
    if (!event || !s_game.open)
        return false;
    if (event->event_type == EVENT_TYPE_MOUSE_CLICK) {
        handle_board_tap(event->data.mouse.x, event->data.mouse.y);
        return true;
    }
    if (event->event_type == EVENT_TYPE_TOUCH_DOWN)
        return true;
    if (event->event_type == EVENT_TYPE_TOUCH_UP) {
        handle_board_tap(event->data.touch.x, event->data.touch.y);
        return true;
    }
    return false;
}

static bool on_game_close(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    games_close();
    return true;
}

static int next_game_id(int prev)
{
    int id = (int)((time(NULL) & 0x7FFF) + 1);
    if (id == prev)
        id = (id % 0x7FFF) + 1;
    return id;
}

static bool on_game_reset(AromaNode *node, void *user_data)
{
    (void)node;
    (void)user_data;
    s_game.game_id = next_game_id(s_game.game_id);
    if (s_game.kind == GAME_TTT) {
        memcpy(s_game.ttt, ".........", 10);
        s_game.ttt_turn = 'X';
        s_game.ttt_state = 'P';
        s_game.my_ttt_side = 'X';
    } else if (s_game.kind == GAME_CHESS) {
        chess_pos_init(&s_game.pos);
        s_game.chess_sel = -1;
        s_game.w_ms = CHESS_START_MS;
        s_game.b_ms = CHESS_START_MS;
        s_game.my_chess_side = 'w';
        s_game.last_tick_ms = monotonic_ms();
    }
    game_send_control("JOIN");
    game_render();
    game_send_state();
    return true;
}

bool games_build_ui(void)
{
    s_game.fb = malloc((size_t)CANVAS_PX * CANVAS_PX * 4);
    s_game.overlay = aroma_container_create(
        g.root, 0, 0, g.screen_width, g.screen_height);
    if (!s_game.fb || !s_game.overlay)
        return false;
    aroma_node_set_z_index(s_game.overlay, 90);
    add_card(s_game.overlay, 0, 0, g.screen_width, g.screen_height,
             COLOR_CANVAS, 0);

    int size = g.screen_width - 24;
    if (size > 384) size = 384;
    if (size > g.screen_height - 170) size = g.screen_height - 170;
    if (size < 200) size = 200;
    int ox = (g.screen_width - size) / 2;

    add_icon_button(s_game.overlay, AROMA_ICON_ARROW_BACK, "Back",
                    ox, 16, 44, on_game_close, NULL, BUTTON_TYPE_TEXT);
    s_game.title = add_label(s_game.overlay, "Games", ox + 52, 24,
                             LABEL_STYLE_LABEL_LARGE, g.title_font, COLOR_TEXT);
    add_button(s_game.overlay, "New", ox + size - 72, 16, 72, 44,
               on_game_reset, NULL, BUTTON_TYPE_TONAL);
    s_game.status = add_label(s_game.overlay, "", ox + 8, 68,
                              LABEL_STYLE_LABEL_MEDIUM, g.body_font, COLOR_PRIMARY);
    s_game.score_label = add_label(s_game.overlay, "", ox + 8, 92,
                                   LABEL_STYLE_LABEL_SMALL, g.small_font, COLOR_MUTED);
    s_game.clock_w_label = add_label(s_game.overlay, "W 05:00", ox + 8, 118 + size + 10,
                                     LABEL_STYLE_LABEL_MEDIUM, g.body_font, COLOR_PRIMARY);
    s_game.clock_b_label = add_label(s_game.overlay, "B 05:00", ox + size - 78, 118 + size + 10,
                                     LABEL_STYLE_LABEL_MEDIUM, g.body_font, COLOR_MUTED);

    s_game.canvas = aroma_video_create(s_game.overlay, NULL,
                                       ox, 118, size, size);
    if (!s_game.canvas)
        return false;
    aroma_video_set_show_controls(s_game.canvas, false);
    aroma_video_set_corner_radius(s_game.canvas, 12.0f);
    aroma_event_subscribe(s_game.canvas->node_id, EVENT_TYPE_MOUSE_CLICK,
                          on_canvas_event, NULL, 100);
    aroma_event_subscribe(s_game.canvas->node_id, EVENT_TYPE_TOUCH_DOWN,
                          on_canvas_event, NULL, 100);
    aroma_event_subscribe(s_game.canvas->node_id, EVENT_TYPE_TOUCH_UP,
                          on_canvas_event, NULL, 100);
    aroma_node_set_hidden(s_game.overlay, true);

    memcpy(s_game.ttt, ".........", 10);
    s_game.ttt_turn = 'X';
    s_game.ttt_state = 'P';
    chess_pos_init(&s_game.pos);
    s_game.chess_sel = -1;
    s_game.w_ms = CHESS_START_MS;
    s_game.b_ms = CHESS_START_MS;
    s_game.last_tick_ms = monotonic_ms();
    return true;
}

void games_tick(void)
{
    if (!s_game.open || s_game.kind != GAME_CHESS || !s_game.peer_joined ||
        p2p_transfer_progress(NULL, NULL, NULL, NULL)) {
        s_game.last_tick_ms = monotonic_ms();
        return;
    }
    if (s_game.pos.status != CHESS_STATUS_PLAYING &&
        s_game.pos.status != CHESS_STATUS_CHECK)
        return;
    uint64_t now = monotonic_ms();
    if (s_game.last_tick_ms == 0) {
        s_game.last_tick_ms = now;
        return;
    }
    int dt = (int)(now - s_game.last_tick_ms);
    if (dt < 250)
        return;
    s_game.last_tick_ms = now;

    if (s_game.pos.turn == 'w')
        s_game.w_ms -= dt;
    else
        s_game.b_ms -= dt;

    if (s_game.w_ms <= 0) {
        s_game.w_ms = 0;
        s_game.pos.status = CHESS_STATUS_BLACK_WIN;
        game_render();
        game_send_state();
        return;
    }
    if (s_game.b_ms <= 0) {
        s_game.b_ms = 0;
        s_game.pos.status = CHESS_STATUS_WHITE_WIN;
        game_render();
        game_send_state();
        return;
    }
    update_clocks_and_score_ui();
    aroma_ui_request_redraw(NULL);
}

static bool g_self_left;
static int g_latest_gid;
static bool g_self_is_host;
static bool g_peer_is_host;

static bool parse_game_meta(const char *text, const char **out_pfx,
                            int *out_gid, bool *out_leave, bool *out_join,
                            bool *out_ack)
{
    if (!text)
        return false;
    const char *pfx = NULL;
    if (strncmp(text, TTT_PREFIX, strlen(TTT_PREFIX)) == 0)
        pfx = TTT_PREFIX;
    else if (strncmp(text, CHESS_PREFIX, strlen(CHESS_PREFIX)) == 0)
        pfx = CHESS_PREFIX;
    else
        return false;
    const char *body = text + strlen(pfx);
    if (out_pfx) *out_pfx = pfx;
    int gid = 0;
    bool is_leave = false, is_join = false, is_ack = false;
    if (strncmp(body, "LEAVE:", 6) == 0) {
        is_leave = true;
        sscanf(body + 6, "%d", &gid);
    } else if (strncmp(body, "JOIN:", 5) == 0) {
        is_join = true;
        sscanf(body + 5, "%d", &gid);
    } else if (strncmp(body, "ACK:", 4) == 0) {
        is_ack = true;
        sscanf(body + 4, "%d", &gid);
    } else {
        sscanf(body, "%d", &gid);
    }
    if (out_gid) *out_gid = gid;
    if (out_leave) *out_leave = is_leave;
    if (out_join) *out_join = is_join;
    if (out_ack) *out_ack = is_ack;
    return true;
}

void games_sync_from_channel(int channel_index)
{
    if (s_game.kind == GAME_NONE || channel_index < 0 ||
        channel_index >= g.channel_count)
        return;
    ChatChannel *ch = &g.channels[channel_index];
    const char *pfx = s_game.kind == GAME_TTT ? TTT_PREFIX : CHESS_PREFIX;
    size_t plen = strlen(pfx);

    bool updated = false;
    bool seen_peer_presence = false;
    bool seen_self_presence = false;
    bool peer_here = false;
    bool self_left = true;
    bool got_board = false;
    int latest_gid = 0;
    bool self_host = false;
    bool peer_host = false;
    bool seen_host = false;

    for (int i = ch->message_count - 1; i >= 0; --i) {
        const ChatMessage *m = &ch->messages[i];
        const char *txt = m->text;
        if (strncmp(txt, pfx, plen) != 0)
            continue;
        const char *body = txt + plen;
        bool own = is_own_message(m);

        int mgid = 0;
        bool mleave = false, mjoin = false, mack = false;
        if (!parse_game_meta(txt, NULL, &mgid, &mleave, &mjoin, &mack))
            continue;
        if (latest_gid == 0 && mgid > 0)
            latest_gid = mgid;
        if (latest_gid > 0 && mgid > 0 && mgid != latest_gid)
            break;

        if (!seen_peer_presence && !own) {
            if (mjoin || mack) {
                peer_here = true;
                seen_peer_presence = true;
            } else if (mleave) {
                peer_here = false;
                seen_peer_presence = true;
            }
        }
        if (!seen_self_presence && own) {
            if (mjoin || mack) {
                self_left = false;
                seen_self_presence = true;
            } else if (mleave) {
                self_left = true;
                seen_self_presence = true;
            }
        }
        if (!seen_host && mjoin) {
            seen_host = true;
            self_host = own;
            peer_host = !own;
        } else if (!seen_host && mack) {
            self_host = !own;
            peer_host = own;
        }

        if (!got_board && s_game.kind == GAME_TTT && !mleave && !mjoin && !mack) {
            int gid = 0;
            char turn = 'X', state = 'P', board[16] = {0};
            if (sscanf(body, "%d:%c:%9[^:]:%c]", &gid, &turn, board, &state) == 4 &&
                strlen(board) == 9) {
                got_board = true;
                if (gid != s_game.game_id || turn != s_game.ttt_turn ||
                    state != s_game.ttt_state || memcmp(s_game.ttt, board, 9) != 0) {
                    s_game.game_id = gid;
                    s_game.ttt_turn = turn;
                    s_game.ttt_state = state;
                    memcpy(s_game.ttt, board, 9);
                    s_game.ttt[9] = '\0';
                    updated = true;
                }
            }
        } else if (!got_board && s_game.kind == GAME_CHESS && !mleave && !mjoin && !mack) {
            int gid = 0, ep = -1, half = 0, wms = CHESS_START_MS, bms = CHESS_START_MS;
            char turn = 'w', state = 'P', board[80] = {0}, castle[8] = {0};
            if (sscanf(body, "%d:%c:%64[^:]:%4[^:]:%d:%d:%d:%d:%c]",
                       &gid, &turn, board, castle, &ep, &half, &wms, &bms, &state) == 9 &&
                strlen(board) == 64) {
                got_board = true;
                if (gid != s_game.game_id || turn != s_game.pos.turn ||
                    state != (char)s_game.pos.status ||
                    memcmp(s_game.pos.board, board, 64) != 0) {
                    s_game.game_id = gid;
                    s_game.pos.turn = turn;
                    s_game.pos.castle = chess_pos_parse_castle(castle);
                    s_game.pos.ep = ep;
                    s_game.pos.halfmove = half;
                    s_game.pos.status = (ChessStatus)state;
                    memcpy(s_game.pos.board, board, 64);
                    s_game.pos.board[64] = '\0';
                    s_game.w_ms = wms;
                    s_game.b_ms = bms;
                    s_game.chess_sel = -1;
                    s_game.last_tick_ms = monotonic_ms();
                    updated = true;
                }
            }
        }
    }

    g_self_left = self_left;
    g_latest_gid = latest_gid;
    g_self_is_host = self_host;
    g_peer_is_host = peer_host;

    if (latest_gid > 0 && latest_gid != s_game.game_id) {
        s_game.game_id = latest_gid;
        if (!got_board) {
            if (s_game.kind == GAME_TTT) {
                memcpy(s_game.ttt, ".........", 10);
                s_game.ttt_turn = 'X';
                s_game.ttt_state = 'P';
            } else if (s_game.kind == GAME_CHESS) {
                chess_pos_init(&s_game.pos);
                s_game.chess_sel = -1;
                s_game.w_ms = CHESS_START_MS;
                s_game.b_ms = CHESS_START_MS;
            }
        }
        updated = true;
    }

    if (self_host || peer_host) {
        char want_side = self_host
                             ? (s_game.kind == GAME_TTT ? 'X' : 'w')
                             : (s_game.kind == GAME_TTT ? 'O' : 'b');
        if (s_game.kind == GAME_TTT && s_game.my_ttt_side != want_side) {
            s_game.my_ttt_side = want_side;
            updated = true;
        } else if (s_game.kind == GAME_CHESS && s_game.my_chess_side != want_side) {
            s_game.my_chess_side = want_side;
            s_game.chess_sel = -1;
            updated = true;
        }
    }

    if (peer_here != s_game.peer_joined) {
        s_game.peer_joined = peer_here;
        s_game.last_tick_ms = monotonic_ms();
        updated = true;
    }
    if (updated && s_game.open)
        game_render();
}

bool games_format_invite(const char *sender, const char *text, char *out,
                         int out_size, GameKind *out_kind)
{
    if (!text || !out || out_size <= 0)
        return false;
    const char *who = (sender && sender[0]) ? sender : "Someone";
    if (strncmp(text, TTT_PREFIX, strlen(TTT_PREFIX)) == 0) {
        const char *body = text + strlen(TTT_PREFIX);
        if (strncmp(body, "LEAVE:", 6) == 0) {
            if (out_kind) *out_kind = GAME_NONE;
            snprintf(out, (size_t)out_size, "%s left Tic-Tac-Toe", who);
        } else {
            if (out_kind) *out_kind = GAME_TTT;
            snprintf(out, (size_t)out_size,
                     "%s joined a Tic-Tac-Toe, click to join them!", who);
        }
        return true;
    }
    if (strncmp(text, CHESS_PREFIX, strlen(CHESS_PREFIX)) == 0) {
        const char *body = text + strlen(CHESS_PREFIX);
        if (strncmp(body, "LEAVE:", 6) == 0) {
            if (out_kind) *out_kind = GAME_NONE;
            snprintf(out, (size_t)out_size, "%s left Chess", who);
        } else {
            if (out_kind) *out_kind = GAME_CHESS;
            snprintf(out, (size_t)out_size,
                     "%s joined a Chess, click to join them!", who);
        }
        return true;
    }
    return false;
}

bool games_can_join_message(int channel_index, int message_index)
{
    if (channel_index < 0 || channel_index >= g.channel_count)
        return false;
    ChatChannel *ch = &g.channels[channel_index];
    if (message_index < 0 || message_index >= ch->message_count)
        return false;
    const char *pfx = NULL;
    int gid = 0;
    bool is_leave = false;
    if (!parse_game_meta(ch->messages[message_index].text, &pfx, &gid,
                         &is_leave, NULL, NULL))
        return false;
    if (is_leave)
        return false;

    bool self_left = false;
    bool peer_left = false;
    bool seen_self = false;
    bool seen_peer = false;
    size_t plen = strlen(pfx);
    for (int i = ch->message_count - 1; i >= message_index; --i) {
        const ChatMessage *m = &ch->messages[i];
        if (strncmp(m->text, pfx, plen) != 0)
            continue;
        int mgid = 0;
        bool mleave = false, mjoin = false, mack = false;
        if (!parse_game_meta(m->text, NULL, &mgid, &mleave, &mjoin, &mack))
            continue;
        if (gid > 0 && mgid > 0 && mgid != gid)
            return false;
        bool own = is_own_message(m);
        if (own && !seen_self) {
            if (mleave) { self_left = true; seen_self = true; }
            else if (mjoin || mack) { self_left = false; seen_self = true; }
        } else if (!own && !seen_peer) {
            if (mleave) { peer_left = true; seen_peer = true; }
            else if (mjoin || mack) { peer_left = false; seen_peer = true; }
        }
        if (seen_self && seen_peer)
            break;
    }
    if (self_left && peer_left)
        return false;
    return true;
}

bool games_format_preview(const char *text, char *out, int out_size)
{
    return games_format_invite(NULL, text, out, out_size, NULL);
}

void games_open(GameKind kind)
{
    if (!s_game.overlay)
        return;
    if (g.active_channel < 0 || g.active_channel >= g.channel_count) {
        set_status("Open a conversation before starting a game.");
        return;
    }
    if (p2p_transfer_progress(NULL, NULL, NULL, NULL)) {
        set_status("Games are disabled during a file transfer.");
        return;
    }
    close_sheets();
    int new_ch_id = g.channels[g.active_channel].id;
    bool ctx_changed = (s_game.channel_id != new_ch_id || s_game.kind != kind);
    s_game.kind = kind;
    s_game.open = true;
    s_game.peer_joined = false;
    s_game.channel_id = new_ch_id;
    s_game.chess_sel = -1;
    s_game.last_tick_ms = monotonic_ms();
    if (ctx_changed) {
        s_game.game_id = 0;
        s_game.my_ttt_side = 0;
        s_game.my_chess_side = 0;
        memcpy(s_game.ttt, ".........", 10);
        s_game.ttt_turn = 'X';
        s_game.ttt_state = 'P';
        chess_pos_init(&s_game.pos);
        s_game.w_ms = CHESS_START_MS;
        s_game.b_ms = CHESS_START_MS;
    }
    games_sync_from_channel(g.active_channel);
    if (!s_game.peer_joined && g_self_left) {
        s_game.game_id = next_game_id(s_game.game_id);
        g_self_is_host = true;
        g_peer_is_host = false;
        if (kind == GAME_TTT) {
            memcpy(s_game.ttt, ".........", 10);
            s_game.ttt_turn = 'X';
            s_game.ttt_state = 'P';
            s_game.my_ttt_side = 'X';
        } else if (kind == GAME_CHESS) {
            chess_pos_init(&s_game.pos);
            s_game.chess_sel = -1;
            s_game.w_ms = CHESS_START_MS;
            s_game.b_ms = CHESS_START_MS;
            s_game.my_chess_side = 'w';
        }
        game_send_control("JOIN");
    } else if (s_game.peer_joined) {
        if (g_latest_gid > 0)
            s_game.game_id = g_latest_gid;
        if (s_game.game_id == 0)
            s_game.game_id = next_game_id(0);
        if (kind == GAME_TTT)
            s_game.my_ttt_side = g_self_is_host ? 'X' : 'O';
        else if (kind == GAME_CHESS)
            s_game.my_chess_side = g_self_is_host ? 'w' : 'b';
        game_send_control(g_self_is_host ? "JOIN" : "ACK");
    } else {
        if (s_game.game_id == 0)
            s_game.game_id = next_game_id(0);
        if (kind == GAME_TTT)
            s_game.my_ttt_side = 'X';
        else if (kind == GAME_CHESS)
            s_game.my_chess_side = 'w';
        game_send_control("JOIN");
    }
    game_render();
    aroma_node_set_hidden(s_game.overlay, false);
    aroma_ui_request_redraw(NULL);
}

void games_close(void)
{
    if (s_game.open)
        game_send_control("LEAVE");
    s_game.open = false;
    if (s_game.overlay)
        aroma_node_set_hidden(s_game.overlay, true);
    aroma_ui_request_redraw(NULL);
}

bool games_is_open(void)
{
    return s_game.open;
}

bool on_action_sheet_ttt(void *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (g.actions_sheet)
        aroma_bottom_sheet_hide(g.actions_sheet);
    games_open(GAME_TTT);
    return true;
}

bool on_action_sheet_chess(void *node, void *user_data)
{
    (void)node;
    (void)user_data;
    if (g.actions_sheet)
        aroma_bottom_sheet_hide(g.actions_sheet);
    games_open(GAME_CHESS);
    return true;
}

bool on_join_game_message(void *node, void *user_data)
{
    (void)node;
    GameKind kind = (GameKind)(intptr_t)user_data;
    if (kind == GAME_TTT || kind == GAME_CHESS)
        games_open(kind);
    return true;
}
