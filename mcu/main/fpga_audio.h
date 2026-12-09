#pragma once

// Audio link with the FPGA (FPGA 18.39 or newer, see fpga/.../esp_audio_link.v).
// The FPGA is the I2S master at 131072 / 3 = 43690.67 frames/s, 16-bit stereo.
//   TX: music to the FPGA, which mixes it into the speaker / headphone jack.
//   RX: game audio from the FPGA, for Bluetooth headphones.
// Only one direction runs at a time (they use the same I2S controller).

#include "esp_err.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FPGA_AUDIO_RATE 43691      // nearest integer; the FPGA paces the data

// Called with the FPGA version reported at boot. The link exists from 18.39.
void FpgaAudio_SetFpgaVersion(uint8_t Major, uint8_t Minor);
bool FpgaAudio_IsAvailable(void);

// Music to the FPGA (speaker / wired headphones).
esp_err_t FpgaAudio_StartTx(void);
void FpgaAudio_StopTx(void);
bool FpgaAudio_TxRunning(void);
// Blocks up to Timeout_ms; returns bytes accepted (whole 4-byte frames).
size_t FpgaAudio_Write(const int16_t *pSamples, size_t Bytes, uint32_t Timeout_ms);

// Game audio from the FPGA (resampled to 44.1 kHz and handed to GameSink).
typedef void (*FpgaGameSink_t)(const int16_t *pSamples, size_t Frames);
esp_err_t FpgaAudio_StartRx(FpgaGameSink_t GameSink);
void FpgaAudio_StopRx(void);
bool FpgaAudio_RxRunning(void);

// Bits the ESP32 must set in the FPGA system control word (bit 15: music
// link enabled, bit 8: link test mode). The audio backend ORs them in.
uint16_t FpgaAudio_SysCtlBits(void);

// "audio linktest": checks both directions with the FPGA's test mode, finds
// the I2S settings that work, saves them and prints the result. Stops any
// running link first.
int FpgaAudio_RunLinkTest(void);
