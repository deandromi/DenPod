#ifndef DEN_UI_MUSIC_GAME_H
#define DEN_UI_MUSIC_GAME_H
#include "den_ui_games.h"

enum
{
    DEN_QUIZ_IDLE,
    DEN_QUIZ_LOADING,
    DEN_QUIZ_READY,
    DEN_QUIZ_REVEAL,
    DEN_QUIZ_COMPLETE,
    DEN_QUIZ_EMPTY,
    DEN_QUIZ_ERROR
};
typedef struct den_quiz_save
{
    uint64_t hash[4];
    uint8_t order[4];
    uint8_t count, answer, used, score, selected, stage, attempts, timeline;
} den_quiz_save;
typedef struct den_ui_music_game
{
    den_quiz_save save;
    char title[4][64], artist[4][48];
    uint16_t year[4];
    uint8_t request, dirty, playing, correct, restoring;
    uint32_t scanned, first;
    den_ui_game_rng rng;
} den_ui_music_game;

void den_ui_music_reset(den_ui_music_game *g, int timeline, int fresh);
void den_ui_music_turn(den_ui_music_game *g, int delta);
void den_ui_music_choose(den_ui_music_game *g);
den_err den_ui_music_draw(den_ui_frame *f, const den_ui_music_game *g);
#endif
