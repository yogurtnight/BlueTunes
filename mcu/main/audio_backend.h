#pragma once

#include "esp_err.h"

#include <stdbool.h>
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

// Whether something is plugged into the headphone jack, as reported by the FPGA.
void AudioBackend_OnHeadphoneJack(bool In);

// FPGA version reported at boot (the speaker audio link needs 18.39+, holding
// the game 18.40+).
void AudioBackend_OnFpgaVersion(uint8_t Major, uint8_t Minor);

// Holding the game (FPGA 18.40+): the core stays in reset, so nothing runs
// (boot menu, EXIT GAME). SetBootHeld sets the start-up state before the
// FPGA's version is known; SetGameHeld applies it at once.
bool AudioBackend_CanHoldGame(void);
bool AudioBackend_IsGameHeld(void);
void AudioBackend_SetGameHeld(bool Held);
void AudioBackend_SetBootHeld(bool Held);
// Mutes the game everywhere (packet 0x11 bit 0) while HOME's ROM runs.
void AudioBackend_SetGameSilenced(bool Silenced);
// GAME BOY MODE for the next game the console boots (cartridges; FPGA 18.41+:
// the boot ROM reads it). Cleared before anything else boots.
bool AudioBackend_CanBootGbMode(void);
void AudioBackend_SetGbModeBoot(bool On);

// The message about saving over the game (FPGA 18.48+; it goes with the game
// control bits).
typedef enum { kSaveMessage_None = 0, kSaveMessage_Saving = 1, kSaveMessage_Saved = 2 } SaveMessage_t;
void AudioBackend_SetSaveMessage(SaveMessage_t Message);

// Bits to OR into the system control word sent to the FPGA: bit 0 mutes the
// speaker while game sound goes to Bluetooth headphones, bits 8 and 15 run
// the audio link (see fpga_audio.h).
uint16_t AudioBackend_SysCtlBits(void);

// One log line on the audio state (music, Bluetooth, game sound, buffers,
// free memory), for other modules' error reports.
void AudioBackend_PrintDiag(const char *pPrefix);
