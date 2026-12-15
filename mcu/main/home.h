#pragma once

// HOME: what runs when no game does (see home_ui.h). With BOOT MENU on the
// game is held at power-on and HOME comes up; EXIT GAME (in the SD game list)
// holds the game at any time. Needs FPGA 18.40+ to hold the game.

#include "esp_err.h"

#include <stdbool.h>

// Reads the BOOT MENU setting; call before the FPGA link starts.
esp_err_t Home_Init(void);

bool Home_IsGameRunning(void);
// A game runs and the FPGA can hold it (EXIT GAME works for cartridges too).
bool Home_CanExitGame(void);
// Stops the running game (saving an SD game first) and shows HOME.
esp_err_t Home_ExitGame(void);
// Before an SD game starts: let go of the hold (the load resets the core).
void Home_BeforeGameStart(void);
