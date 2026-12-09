#pragma once

#include "esp_err.h"

// Starts the audio pieces (output buffer, MP3 player, Bluetooth manager) and
// connects them to the AUDIO menu tab. Bluetooth itself stays off until the
// user turns it on.
esp_err_t AudioBackend_Init(void);

esp_err_t AudioBackend_RegisterConsoleCommands(void);
