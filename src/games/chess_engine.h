#ifndef AROMA_CHESS_ENGINE_H
#define AROMA_CHESS_ENGINE_H

#include <stdbool.h>
#include <stddef.h>

#define CHESS_CASTLE_WK 1
#define CHESS_CASTLE_WQ 2
#define CHESS_CASTLE_BK 4
#define CHESS_CASTLE_BQ 8

typedef enum ChessStatus {
    CHESS_STATUS_PLAYING = 'P',
    CHESS_STATUS_CHECK = 'C',
    CHESS_STATUS_WHITE_WIN = 'W',
    CHESS_STATUS_BLACK_WIN = 'B',
    CHESS_STATUS_DRAW = 'D'
} ChessStatus;

typedef struct ChessPos {
    char board[65];
    char turn;
    int castle;
    int ep;
    int halfmove;
    int fullmove;
    ChessStatus status;
} ChessPos;

void chess_pos_init(ChessPos *pos);
bool chess_pos_is_legal_move(const ChessPos *pos, int from, int to);
bool chess_pos_make_move(ChessPos *pos, int from, int to, char promo);
int chess_pos_legal_targets(const ChessPos *pos, int from, int targets[64]);
bool chess_pos_in_check(const ChessPos *pos, char side);
ChessStatus chess_pos_evaluate(const ChessPos *pos);

void chess_pos_castle_str(const ChessPos *pos, char out[5]);
int chess_pos_parse_castle(const char *s);

#endif
