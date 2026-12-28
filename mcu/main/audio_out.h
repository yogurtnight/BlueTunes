#pragma once

// Routes music to the current output and mixes game audio for Bluetooth.
//   Bluetooth headphones: music (44.1 kHz) + game audio from the FPGA, pulled
//                         by the Bluetooth stack through AudioOut_Read().
//   FPGA (speaker / wired headphones): music at the FPGA link rate; the FPGA
//                         mixes it with the game sound.
// 16-bit interleaved stereo throughout.

#include "esp_err.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    kAudioOut_SampleRate = 44100,
    kAudioOut_Channels = 2,
    kAudioOut_MaxVolume = 16,
};

typedef enum {
    kAudioSink_None,
    kAudioSink_Bluetooth,
    kAudioSink_Fpga,
} AudioSink_t;

esp_err_t AudioOut_Init(void);

// Set by the audio backend. Producers write at AudioOut_GetRate().
void AudioOut_SetSink(AudioSink_t Sink);
AudioSink_t AudioOut_GetSink(void);
// Wired headphones in the jack (the FPGA reports it with the volume wheel).
void AudioOut_SetHeadphoneJack(bool In);
bool AudioOut_HeadphoneJack(void);
bool AudioOut_IsOnSpeaker(void);
// The timer's beeps on the speaker (nothing in the jack): as loud as the
// loudest game sound with the volume wheel at its top, also with it lower, as
// far as that goes.
void AudioOut_SetSpeakerAlarm(bool On);
uint32_t AudioOut_GetRate(void);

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

// Music level (AUDIO > MUSIC VOL): music relative to the game, 0..16, saved.
uint8_t AudioOut_GetVolume(void);
void AudioOut_SetVolume(uint8_t Volume);

// Master level from the volume wheel, applied to the Bluetooth mix only when
// enabled (headphones that can't set their own volume).
void AudioOut_SetMasterLevel(uint8_t Level);
void AudioOut_SetSoftwareVolume(bool Enabled);

// Game audio from the FPGA, for Bluetooth headphones (44.1 kHz).
esp_err_t AudioOut_StartGame(void);
void AudioOut_StopGame(void);
// Game sound running on a small RAM buffer while the music isn't playing:
// move it to the music's IRAM buffer. Returns true when it did.
bool AudioOut_UpgradeGame(void);
// Frees the game buffer (game link must be stopped); StartGame makes it again.
void AudioOut_FreeGame(void);
// True while the game buffer's memory is still taken.
bool AudioOut_GameBufferHeld(void);
// One line for the log: buffer sizes and where they are.
void AudioOut_DescribeBuffers(char *pOut, size_t Size);
void AudioOut_WriteGame(const int16_t *pSamples, size_t Frames);
// Game audio wasn't silent within the last few seconds.
bool AudioOut_GameActive(void);
// Leave the game out of the Bluetooth mix (it keeps arriving, so it comes
// back instantly). Used for MUTE GAME while music plays.
void AudioOut_SetGameMuted(bool Muted);

uint32_t AudioOut_GetUnderruns(void);

// Extra measurements in the log (audio level, decoder speed, volume wheel).
// Off by default; "music debug on" in the console turns them on.
// Speaker/wired headphones only: music is lowered by this many dB (saved),
// more near the top of the volume wheel if it would clip (SoundFx_SpeakerGainQ15).
uint8_t AudioOut_GetSpeakerHeadroom(void);
void AudioOut_SetSpeakerHeadroom(uint8_t Db);
// The volume wheel's codec register, as reported by the FPGA.
void AudioOut_SetWheelRaw(uint8_t Raw);
// Loud: the FPGA's webcam mix expects the louder music (18.50+). GamePeak: the
// game's loudest possible sample in the speaker mix now.
void AudioOut_SetSpeakerMix(bool Loud, uint16_t GamePeak);

void AudioOut_SetVerbose(bool Verbose);
bool AudioOut_IsVerbose(void);
