#pragma once

// Song Quiz: a few seconds from somewhere in a song, five titles, and more
// points the faster you pick. The rules and the picking of songs (from the
// library index); music_player.c plays the clips, quiz_ui.c shows it. Menu
// task only.

#include "audio_ui.h"
#include "esp_err.h"

// Prepare: called before the first clip, and after an interruption (the
// audio backend connects headphones there).
void SongQuiz_Init(esp_err_t (*Prepare)(void));

void SongQuiz_Start(void);                  // a new game; stops the music
const AudioUIQuiz_t *SongQuiz_Update(void); // moves it on; call often
void SongQuiz_Answer(int Choice);
void SongQuiz_Next(void);                   // don't wait after an answer; go on after a pause
void SongQuiz_Pause(void);                  // the same question comes again with another song
void SongQuiz_Stop(void);
uint16_t SongQuiz_GetBest(void);        // the saved best score (0: none)
void SongQuiz_EraseBest(void);                   // and frees what it uses
