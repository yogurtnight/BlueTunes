#pragma once

// SONG QUIZ on the screen (part of the AUDIO tab, see audio_ui.c).

#include "audio_ui.h"
#include "button.h"
#include "lvgl.h"

void QuizUI_Draw(lv_obj_t *pScreen, lv_color_t Accent, const AudioUIQuiz_t *pQuiz);
bool QuizUI_OnButton(Button_t Button, const AudioUIBackend_t *pBackend);    // false: leave it
void QuizUI_Close(void);
