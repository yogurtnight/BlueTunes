#pragma once

#include "esp_err.h"

// Starts the audio pieces (output buffer, MP3 player, Bluetooth manager) and
// connects them to the AUDIO menu tab. Bluetooth itself stays off until the
// user turns it on.
esp_err_t AudioBackend_Init(void);

esp_err_t AudioBackend_RegisterConsoleCommands(void);

// The Chromatic's volume wheel position, 0..100, as reported by the FPGA
// (several times a second, also during games). Turning it sets the music and
// headphone volume.
void AudioBackend_OnVolumeWheel(uint8_t Percent);
