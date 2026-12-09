#pragma once

// One MP3 decoder (minimp3) whose ~19 KB of floating-point working arrays are
// placed in the ESP32's spare instruction RAM when there is room, leaving the
// normal data RAM to the Bluetooth stack. Only 32-bit float values live there,
// which that memory supports. Falls back to normal RAM when IRAM is full.
#include <stdint.h>
#include "minimp3.h"

typedef struct Mp3Decoder Mp3Decoder_t;

Mp3Decoder_t *Mp3Decoder_Create(void);
void Mp3Decoder_Destroy(Mp3Decoder_t *pDec);
// Start of a new file.
void Mp3Decoder_Reset(Mp3Decoder_t *pDec);
// Same as mp3dec_decode_frame().
int Mp3Decoder_Decode(Mp3Decoder_t *pDec, const uint8_t *pMp3, int Bytes, int16_t *pPcm,
                      mp3dec_frame_info_t *pInfo);
// Bytes of normal RAM / instruction RAM the decoder holds (for the log).
void Mp3Decoder_Usage(const Mp3Decoder_t *pDec, uint32_t *pDram, uint32_t *pIram);
