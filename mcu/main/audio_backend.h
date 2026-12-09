#pragma once

#include "esp_err.h"

#include <stdint.h>

// Starts the audio pieces (output buffer, MP3 player, Bluetooth manager) and
// connects them to the AUDIO menu tab. Bluetooth itself stays off until the
// user turns it on.
esp_err_t AudioBackend_Init(void);

esp_err_t AudioBackend_RegisterConsoleCommands(void);

// The Chromatic's volume wheel position, 0..100, as reported by the FPGA
// (several times a second, also during games). Turning it sets the music and
// headphone volume.
void AudioBackend_OnVolumeWheel(uint8_t Percent);

// FPGA version reported at boot (the speaker audio link needs 18.39+).
void AudioBackend_OnFpgaVersion(uint8_t Major, uint8_t Minor);

// Bits to OR into the system control word sent to the FPGA: bit 0 mutes the
// speaker while game sound goes to Bluetooth headphones, bits 8 and 15 run
// the audio link (see fpga_audio.h).
uint16_t AudioBackend_SysCtlBits(void);
