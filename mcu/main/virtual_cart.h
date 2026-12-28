#pragma once

#include "esp_err.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

esp_err_t VirtualCart_Start(const char *pPath);
// Runs a ROM that is part of the firmware: 32 KB without save memory, of which
// only the start is given (the rest is zeros). pStart must stay valid. Uses the
// SD card only to save the game it replaces.
esp_err_t VirtualCart_StartBuiltIn(const uint8_t *pStart, size_t Size);
esp_err_t VirtualCart_Stop(void);
bool VirtualCart_IsActive(void);
bool VirtualCart_IsBusy(void);

esp_err_t VirtualCart_RegisterConsoleCommands(void);
