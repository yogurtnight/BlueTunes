#pragma once

// Streaming linear-interpolation resampler for interleaved stereo int16.
// Cheap enough for the ESP32 alongside MP3 decoding and SBC encoding. Plain C
// with no ESP-IDF dependencies so it can be unit-tested on a PC.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct Resampler {
    uint32_t InRate;
    uint32_t OutRate;
    uint64_t Step;      // input frames per output frame, Q32
    uint64_t Phase;     // position of the next output, Q32, relative to Prev
    int16_t Prev[2];    // last input frame of the previous call
    bool HavePrev;
} Resampler_t;

void Resampler_Init(Resampler_t *pR, uint32_t InRate, uint32_t OutRate);

// Largest number of output frames Resampler_Process can produce for InFrames.
size_t Resampler_MaxOutput(const Resampler_t *pR, size_t InFrames);

// Consumes all InFrames input frames and returns the number of output frames
// written. OutCapacity must be at least Resampler_MaxOutput(pR, InFrames).
size_t Resampler_Process(Resampler_t *pR, const int16_t *pIn, size_t InFrames,
                         int16_t *pOut, size_t OutCapacity);
