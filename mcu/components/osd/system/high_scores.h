#pragma once

// The games' best scores, and erasing them (SYSTEM: Extras, Games).

#include "extras.h"

extern const ExtrasApp_t HighScores_App;

// The saved best score of a game (0: none). (Song Quiz saves its own.)
typedef enum { kHighScore_Bricks, kNumHighScores } HighScore_t;
uint16_t HighScores_Get(HighScore_t Game);
bool HighScores_Report(HighScore_t Game, uint16_t Score);      // true: a new best one
