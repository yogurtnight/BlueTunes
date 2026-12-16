#pragma once

// One MP3 decoder (minimp3) with its working memory in several separately
// allocated blocks instead of one large one or the task stack.
#include <stdint.h>
#include "minimp3.h"

typedef struct Mp3Decoder Mp3Decoder_t;

Mp3Decoder_t *Mp3Decoder_Create(void);
// A second decoder (~7 KB instead of ~23 KB) that borrows pBase's per-frame
// working memory. Only for use on the same task as pBase, one frame at a
// time; destroy it before pBase.
Mp3Decoder_t *Mp3Decoder_CreateShared(Mp3Decoder_t *pBase);
void Mp3Decoder_Destroy(Mp3Decoder_t *pDec);
// Start of a new file.
void Mp3Decoder_Reset(Mp3Decoder_t *pDec);
// Same as mp3dec_decode_frame().
int Mp3Decoder_Decode(Mp3Decoder_t *pDec, const uint8_t *pMp3, int Bytes, int16_t *pPcm,
                      mp3dec_frame_info_t *pInfo);
// Bytes of normal RAM / instruction RAM the decoder holds (for the log).
void Mp3Decoder_Usage(const Mp3Decoder_t *pDec, uint32_t *pDram, uint32_t *pIram);
