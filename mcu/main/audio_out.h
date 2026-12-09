#pragma once

// The PCM buffer between audio producers (the MP3 player now; game audio in
// part 2) and the Bluetooth output. Everything in here is 44.1 kHz, 16-bit,
// interleaved stereo.

#include "esp_err.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    kAudioOut_SampleRate = 44100,
    kAudioOut_Channels = 2,
    kAudioOut_MaxVolume = 16,
};

esp_err_t AudioOut_Init(void);

// Allocates the PCM buffer if it doesn't exist yet. Producers call this
// before their first write.
esp_err_t AudioOut_EnsureBuffer(void);

// Producer side. Blocks for up to Timeout_ms while the buffer is full; returns
// the number of bytes actually queued.
size_t AudioOut_Write(const int16_t *pSamples, size_t Bytes, uint32_t Timeout_ms);

// Drops everything queued (used on stop / track skip).
// True once the audio buffer exists (see AudioOut_EnsureBuffer).
bool AudioOut_IsReady(void);
void AudioOut_Flush(void);

// Consumer side (Bluetooth stack task). Always fills Bytes; pads with silence
// when the buffer runs dry. Applies the volume.
void AudioOut_Read(int16_t *pSamples, size_t Bytes);

// Producers set this while they have audio to play.
void AudioOut_SetActive(bool Active);
bool AudioOut_IsActive(void);

uint8_t AudioOut_GetVolume(void);
void AudioOut_SetVolume(uint8_t Volume);       // 0..kAudioOut_MaxVolume, saved
void AudioOut_SetVolumeUnsaved(uint8_t Volume); // same, without writing flash (volume wheel)

// When the headphones apply the volume themselves, send audio at full level
// instead of scaling it down here.
void AudioOut_SetSoftwareVolume(bool Enabled);

uint32_t AudioOut_GetUnderruns(void);

// Extra measurements in the log (audio level, decoder speed, volume wheel).
// Off by default; "music debug on" in the console turns them on.
void AudioOut_SetVerbose(bool Verbose);
bool AudioOut_IsVerbose(void);
