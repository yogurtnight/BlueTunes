#pragma once

// HOME: what runs when no game does (see home_ui.h): a tiny ROM that is
// part of the firmware (home_rom.h) runs as an SD game would, so the menu has
// a picture to be drawn into; no SD card is needed. EXIT GAME (in the SD game list) starts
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

// ChroMagician (PC) mode stops whatever runs, and when it ends the cartridge
// would start by itself. HOME comes up instead, unless the cartridge was
// running and BOOT MENU is off. Called by pc_backup.c, in this order.
void Home_BeforePCMode(void);           // before the running game is stopped
void Home_HoldForPCMode(void);          // it is stopped
bool Home_ReturnsAfterPCMode(void);     // HOME is still owed
void Home_BeforePCModeEnds(void);
void Home_AfterPCMode(void);            // the cartridge bus is free again
