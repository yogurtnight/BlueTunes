#pragma once

// The timer (SYSTEM: Extras, Applications). It goes on when it isn't on the
// screen, also during a game. When the time is up it beeps wherever music would
// play, and a box covers the menu, until a button is pressed or, in a game,
// the menu is opened.

#include "extras.h"

extern const ExtrasApp_t Countdown_App;

// On every pass of the menu task, whatever is on the screen.
void Countdown_Poll(lv_obj_t *pLayer);
// Before the menu gets a press. true: it was for the alarm.
bool Countdown_TakesPress(void);
