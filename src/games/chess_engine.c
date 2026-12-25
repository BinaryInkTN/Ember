#include "chess_engine.h"
#include <string.h>

static bool is_white(char p) { return p >= 'A' && p <= 'Z'; }
static bool is_black(char p) { return p >= 'a' && p <= 'z'; }
static bool is_side(char p, char side)
{
    return side == 'w' ? is_white(p) : is_black(p);
}

static char lower_p(char p)
{
    return (p >= 'A' && p <= 'Z') ? (char)(p - 'A' + 'a') : p;
}

void chess_pos_init(ChessPos *pos)
{
    memcpy(pos->board,
           "rnbqkbnr"
           "pppppppp"
           "........"
           "........"
           "........"
           "........"
           "PPPPPPPP"
           "RNBQKBNR",
           64);
    pos->board[64] = '\0';
    pos->turn = 'w';
    pos->castle = CHESS_CASTLE_WK | CHESS_CASTLE_WQ |
                  CHESS_CASTLE_BK | CHESS_CASTLE_BQ;
    pos->ep = -1;
    pos->halfmove = 0;
    pos->fullmove = 1;
    pos->status = CHESS_STATUS_PLAYING;
}

static bool path_clear(const char b[65], int r0, int c0, int r1, int c1)
{
    int dr = (r1 > r0) - (r1 < r0);
    int dc = (c1 > c0) - (c1 < c0);
    int r = r0 + dr;
    int c = c0 + dc;
    while (r != r1 || c != c1) {
        if (b[r * 8 + c] != '.')
            return false;
        r += dr;
        c += dc;
    }
    return true;
}

static bool sq_attacked(const char b[65], int sq, char by_side)
{
    int r1 = sq / 8, c1 = sq % 8;
    for (int f = 0; f < 64; ++f) {
        char p = b[f];
        if (!is_side(p, by_side))
            continue;
        int r0 = f / 8, c0 = f % 8;
        int dr = r1 - r0, dc = c1 - c0;
        int adr = dr < 0 ? -dr : dr;
        int adc = dc < 0 ? -dc : dc;
        char lp = lower_p(p);
        if (lp == 'p') {
            int dir = by_side == 'w' ? -1 : 1;
            if (dr == dir && adc == 1)
                return true;
        } else if (lp == 'n') {
            if ((adr == 2 && adc == 1) || (adr == 1 && adc == 2))
                return true;
        } else if (lp == 'b') {
            if (adr == adc && adr > 0 && path_clear(b, r0, c0, r1, c1))
                return true;
        } else if (lp == 'r') {
            if ((dr == 0 || dc == 0) && (adr + adc > 0) &&
                path_clear(b, r0, c0, r1, c1))
                return true;
        } else if (lp == 'q') {
            if ((adr == adc || dr == 0 || dc == 0) && (adr + adc > 0) &&
                path_clear(b, r0, c0, r1, c1))
                return true;
        } else if (lp == 'k') {
            if (adr <= 1 && adc <= 1 && (adr + adc > 0))
                return true;
        }
    }
    return false;
}

bool chess_pos_in_check(const ChessPos *pos, char side)
{
    char king = side == 'w' ? 'K' : 'k';
    int ksq = -1;
    for (int i = 0; i < 64; ++i) {
        if (pos->board[i] == king) {
            ksq = i;
            break;
        }
    }
    if (ksq < 0)
        return true;
    return sq_attacked(pos->board, ksq, side == 'w' ? 'b' : 'w');
}

static bool pseudo_legal(const ChessPos *pos, int from, int to)
{
    if (from < 0 || from >= 64 || to < 0 || to >= 64 || from == to)
        return false;
    char p = pos->board[from];
    char dst = pos->board[to];
    char side = pos->turn;
    char opp = side == 'w' ? 'b' : 'w';
    if (!is_side(p, side) || is_side(dst, side))
        return false;

    int r0 = from / 8, c0 = from % 8;
    int r1 = to / 8, c1 = to % 8;
    int dr = r1 - r0, dc = c1 - c0;
    int adr = dr < 0 ? -dr : dr;
    int adc = dc < 0 ? -dc : dc;
    char lp = lower_p(p);

    if (lp == 'p') {
        int dir = side == 'w' ? -1 : 1;
        int start_r = side == 'w' ? 6 : 1;
        if (dc == 0 && dst == '.') {
            if (dr == dir)
                return true;
            if (r0 == start_r && dr == 2 * dir &&
                pos->board[(r0 + dir) * 8 + c0] == '.')
                return true;
        }
        if (adc == 1 && dr == dir) {
            if (dst != '.' && is_side(dst, opp))
                return true;
            if (to == pos->ep && dst == '.')
                return true;
        }
        return false;
    }
    if (lp == 'n')
        return (adr == 2 && adc == 1) || (adr == 1 && adc == 2);
    if (lp == 'b')
        return adr == adc && path_clear(pos->board, r0, c0, r1, c1);
    if (lp == 'r')
        return (dr == 0 || dc == 0) && path_clear(pos->board, r0, c0, r1, c1);
    if (lp == 'q')
        return (adr == adc || dr == 0 || dc == 0) &&
               path_clear(pos->board, r0, c0, r1, c1);
    if (lp == 'k') {
        if (adr <= 1 && adc <= 1)
            return true;
        if (dr == 0 && adc == 2) {
            if (side == 'w' && from == 60) {
                if (to == 62 && (pos->castle & CHESS_CASTLE_WK) &&
                    pos->board[61] == '.' && pos->board[62] == '.' &&
                    pos->board[63] == 'R' &&
                    !sq_attacked(pos->board, 60, 'b') &&
                    !sq_attacked(pos->board, 61, 'b') &&
                    !sq_attacked(pos->board, 62, 'b'))
                    return true;
                if (to == 58 && (pos->castle & CHESS_CASTLE_WQ) &&
                    pos->board[59] == '.' && pos->board[58] == '.' &&
                    pos->board[57] == '.' && pos->board[56] == 'R' &&
                    !sq_attacked(pos->board, 60, 'b') &&
                    !sq_attacked(pos->board, 59, 'b') &&
                    !sq_attacked(pos->board, 58, 'b'))
                    return true;
            } else if (side == 'b' && from == 4) {
                if (to == 6 && (pos->castle & CHESS_CASTLE_BK) &&
                    pos->board[5] == '.' && pos->board[6] == '.' &&
                    pos->board[7] == 'r' &&
                    !sq_attacked(pos->board, 4, 'w') &&
                    !sq_attacked(pos->board, 5, 'w') &&
                    !sq_attacked(pos->board, 6, 'w'))
                    return true;
                if (to == 2 && (pos->castle & CHESS_CASTLE_BQ) &&
                    pos->board[3] == '.' && pos->board[2] == '.' &&
                    pos->board[1] == '.' && pos->board[0] == 'r' &&
                    !sq_attacked(pos->board, 4, 'w') &&
                    !sq_attacked(pos->board, 3, 'w') &&
                    !sq_attacked(pos->board, 2, 'w'))
                    return true;
            }
        }
    }
    return false;
}

static void apply_raw(ChessPos *out, const ChessPos *in, int from, int to,
                      char promo)
{
    *out = *in;
    char p = out->board[from];
    char cap = out->board[to];
    char lp = lower_p(p);
    int r0 = from / 8, c0 = from % 8;
    int r1 = to / 8, c1 = to % 8;

    out->board[from] = '.';
    out->ep = -1;

    if (lp == 'p' && to == in->ep && cap == '.') {
        int cap_sq = (in->turn == 'w') ? (to + 8) : (to - 8);
        out->board[cap_sq] = '.';
        cap = 'p';
    }

    if (lp == 'p' && (r1 == 0 || r1 == 7)) {
        char pr = promo ? lower_p(promo) : 'q';
        if (pr != 'q' && pr != 'r' && pr != 'b' && pr != 'n')
            pr = 'q';
        p = in->turn == 'w' ? (char)(pr - 'a' + 'A') : pr;
    }

    out->board[to] = p;

    if (lp == 'p' && (r1 - r0 == -2 || r1 - r0 == 2))
        out->ep = ((r0 + r1) / 2) * 8 + c0;

    if (lp == 'k' && (c1 - c0 == 2 || c1 - c0 == -2)) {
        if (to == 62) {
            out->board[63] = '.';
            out->board[61] = 'R';
        } else if (to == 58) {
            out->board[56] = '.';
            out->board[59] = 'R';
        } else if (to == 6) {
            out->board[7] = '.';
            out->board[5] = 'r';
        } else if (to == 2) {
            out->board[0] = '.';
            out->board[3] = 'r';
        }
    }

    if (from == 60 || to == 60)
        out->castle &= ~(CHESS_CASTLE_WK | CHESS_CASTLE_WQ);
    if (from == 4 || to == 4)
        out->castle &= ~(CHESS_CASTLE_BK | CHESS_CASTLE_BQ);
    if (from == 63 || to == 63) out->castle &= ~CHESS_CASTLE_WK;
    if (from == 56 || to == 56) out->castle &= ~CHESS_CASTLE_WQ;
    if (from == 7 || to == 7) out->castle &= ~CHESS_CASTLE_BK;
    if (from == 0 || to == 0) out->castle &= ~CHESS_CASTLE_BQ;

    if (lp == 'p' || cap != '.')
        out->halfmove = 0;
    else
        out->halfmove++;

    if (in->turn == 'b')
        out->fullmove++;
    out->turn = in->turn == 'w' ? 'b' : 'w';
}

bool chess_pos_is_legal_move(const ChessPos *pos, int from, int to)
{
    if (!pseudo_legal(pos, from, to))
        return false;
    ChessPos tmp;
    apply_raw(&tmp, pos, from, to, 'q');
    return !chess_pos_in_check(&tmp, pos->turn);
}

int chess_pos_legal_targets(const ChessPos *pos, int from, int targets[64])
{
    int count = 0;
    for (int t = 0; t < 64; ++t) {
        if (chess_pos_is_legal_move(pos, from, t))
            targets[count++] = t;
    }
    return count;
}

static bool insufficient_material(const char b[65])
{
    int minors = 0;
    for (int i = 0; i < 64; ++i) {
        char lp = lower_p(b[i]);
        if (lp == 'p' || lp == 'r' || lp == 'q')
            return false;
        if (lp == 'b' || lp == 'n')
            minors++;
    }
    return minors <= 1;
}

ChessStatus chess_pos_evaluate(const ChessPos *pos)
{
    if (pos->halfmove >= 100 || insufficient_material(pos->board))
        return CHESS_STATUS_DRAW;

    bool has_legal = false;
    for (int f = 0; f < 64 && !has_legal; ++f) {
        if (!is_side(pos->board[f], pos->turn))
            continue;
        for (int t = 0; t < 64; ++t) {
            if (chess_pos_is_legal_move(pos, f, t)) {
                has_legal = true;
                break;
            }
        }
    }
    bool chk = chess_pos_in_check(pos, pos->turn);
    if (!has_legal) {
        if (chk)
            return pos->turn == 'w' ? CHESS_STATUS_BLACK_WIN
                                    : CHESS_STATUS_WHITE_WIN;
        return CHESS_STATUS_DRAW;
    }
    return chk ? CHESS_STATUS_CHECK : CHESS_STATUS_PLAYING;
}

bool chess_pos_make_move(ChessPos *pos, int from, int to, char promo)
{
    if (!chess_pos_is_legal_move(pos, from, to))
        return false;
    ChessPos next;
    apply_raw(&next, pos, from, to, promo);
    next.status = chess_pos_evaluate(&next);
    *pos = next;
    return true;
}

void chess_pos_castle_str(const ChessPos *pos, char out[5])
{
    int i = 0;
    if (pos->castle & CHESS_CASTLE_WK) out[i++] = 'K';
    if (pos->castle & CHESS_CASTLE_WQ) out[i++] = 'Q';
    if (pos->castle & CHESS_CASTLE_BK) out[i++] = 'k';
    if (pos->castle & CHESS_CASTLE_BQ) out[i++] = 'q';
    if (i == 0) out[i++] = '-';
    out[i] = '\0';
}

int chess_pos_parse_castle(const char *s)
{
    int m = 0;
    if (!s)
        return 0;
    for (; *s; ++s) {
        if (*s == 'K') m |= CHESS_CASTLE_WK;
        else if (*s == 'Q') m |= CHESS_CASTLE_WQ;
        else if (*s == 'k') m |= CHESS_CASTLE_BK;
        else if (*s == 'q') m |= CHESS_CASTLE_BQ;
    }
    return m;
}
