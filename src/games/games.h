#ifndef AROMA_GAMES_H
#define AROMA_GAMES_H

#include <stdbool.h>

typedef enum GameKind {
    GAME_NONE = 0,
    GAME_TTT = 1,
    GAME_CHESS = 2
} GameKind;

bool games_build_ui(void);
void games_open(GameKind kind);
void games_close(void);
bool games_is_open(void);
void games_tick(void);
void games_sync_from_channel(int channel_index);
bool games_format_preview(const char *text, char *out, int out_size);
bool games_format_invite(const char *sender, const char *text, char *out,
                         int out_size, GameKind *out_kind);
bool games_can_join_message(int channel_index, int message_index);

bool on_action_sheet_ttt(void *node, void *user_data);
bool on_action_sheet_chess(void *node, void *user_data);
bool on_join_game_message(void *node, void *user_data);

#endif
