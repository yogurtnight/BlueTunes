#pragma once

// HOME: what runs when no game does (see home_ui.h): a tiny built-in ROM
// (written to the SD card as CHROMAGIC/HOME.GB) runs as an SD game, so the
// menu has a picture to be drawn into. EXIT GAME (in the SD game list) starts
// it at any time; with BOOT MENU on it starts at power-on, and FPGA 18.40+
// holds the cartridge until then.

#include "esp_err.h"

#include <stdbool.h>

// Reads the BOOT MENU setting; call before the FPGA link starts.
esp_err_t Home_Init(void);

bool Home_IsGameRunning(void);
// A game runs (cartridge or SD) that EXIT GAME can stop.
bool Home_CanExitGame(void);
// Switches the running game (saving an SD game) to HOME's ROM.
esp_err_t Home_ExitGame(void);
// Before an SD game starts (it replaces HOME's ROM, or the boot hold).
void Home_BeforeGameStart(void);
