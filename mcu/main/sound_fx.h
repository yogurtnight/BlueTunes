#pragma once

// Music sound settings and the processing behind them (BlueTunes v0.2):
// SOUND CHECK (songs levelled to a common loudness), an equalizer with a few
// presets, MONO, and tape-style SPEED (pitch follows). Plain C without
// ESP-IDF, so it can be tested on a PC; the settings are saved by
// audio_backend.c.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    kEq_Off,
    kEq_Bass,           // bass boost
    kEq_Treble,         // treble boost
    kEq_Vocal,          // voices forward
    kEq_BassTreble,     // both ends up
    kEq_Count,
} SoundEq_t;

enum {
    kSoundFx_SpeedMin = 750,        // 1000 = normal
    kSoundFx_SpeedMax = 1500,
    kSoundFx_SpeedStep = 25,
    // Loudness songs are levelled to, in this meter's units (dBFS, weighted
    // mean square over both channels): about -16 LUFS, like Apple's Sound
    // Check. ReplayGain tags aim at -18 LUFS, so they get an offset;
    // iTunNORM already aims at about -16.
    kSoundFx_TargetCentiDb = -1830,
    kSoundFx_ReplayGainOffsetCentiDb = 200,
    kSoundFx_ItunesOffsetCentiDb = 0,
    // Speaker/wired music with sound check on: this much louder than
    // Bluetooth (wired headphones play quieter than the speaker, so more).
    kSoundFx_SpeakerBoostCentiDb = 300,
    kSoundFx_WiredBoostCentiDb = 600,
    // Bluetooth with sound check on, music and game: a touch lower (by ear:
    // it was much louder than the speaker and wired headphones).
    kSoundFx_BluetoothTrimCentiDb = -300,
    // Bluetooth music with sound check off: today's loud songs are
    // uncomfortably loud on headphones at the top of the wheel. Lowered, but
    // still louder than with sound check on (a song sound check lowers by
    // more than 1.5 dB).
    kSoundFx_BluetoothOffTrimCentiDb = -450,
    // Game sound sounds louder than music the meter calls equally loud
    // (bright square waves, no quiet parts): MUSIC+GAME made it much louder
    // than the music. By ear on the console, a game left as it is (it came
    // out about +7 dB) matches the music: aim the game this much lower.
    kSoundFx_GameOffsetCentiDb = -700,
    kSoundFx_MaxGainCentiDb = 1200, // sound check never moves a song more than this
};

// Settings (any task may read them; set them from the menu).
// SOUND CHECK: off, music + game sound (over Bluetooth), or music only.
typedef enum { kSoundCheck_Off, kSoundCheck_All, kSoundCheck_MusicOnly, kSoundCheck_Count } SoundCheckMode_t;
SoundCheckMode_t SoundFx_GetSoundCheckMode(void);
void SoundFx_SetSoundCheckMode(SoundCheckMode_t Mode);
const char *SoundFx_SoundCheckName(SoundCheckMode_t Mode);     // "OFF", "MUSIC+GAME", "MUSIC ONLY"
bool SoundFx_GetSoundCheck(void);           // for music
bool SoundFx_GetGameSoundCheck(void);
SoundEq_t SoundFx_GetEq(void);
void SoundFx_SetEq(SoundEq_t Eq);
const char *SoundFx_EqName(SoundEq_t Eq);      // "OFF", "BASS", ...
bool SoundFx_GetMono(void);
void SoundFx_SetMono(bool On);
uint16_t SoundFx_GetSpeed(void);               // 1000 = normal
void SoundFx_SetSpeed(uint16_t PerMille);      // rounded to the step, clamped

// Music after resampling (interleaved stereo at Rate): sound check gain
// (centi-dB, 0: none), equalizer, mono, then a limiter so boosts never clip.
// One caller (the player task).
void SoundFx_ProcessMusic(int16_t *pSamples, size_t Frames, uint32_t Rate, int32_t GainCentiDb);

// Mono for a mixed output (music and game sound to Bluetooth). In place.
void SoundFx_Mono(int16_t *pSamples, size_t Frames);
// No click where a sound starts or stops (the game cut off as music starts,
// music running dry): the stereo block is shifted to start at the previous
// output (FromL, FromR), and the shift fades out over ~3 ms.
enum { kSoundFx_SmoothFrames = 128 };
void SoundFx_SmoothJoin(int16_t *pSamples, size_t Frames, int16_t FromL, int16_t FromR);

// Loudness meter for SOUND CHECK: mean square after a filter that, like
// ReplayGain 2 / EBU R128, counts deep bass less and the presence range more.
typedef struct {
    float x1[2], x2[2], y1[2], y2[2];   // high-pass state per channel
    float s1[2], s2[2], t1[2], t2[2];   // high-shelf state
    uint32_t Rate;
    float Hp[5], Hs[5];
    double Sum;                         // blocks louder than the silence gate
    uint64_t Samples;
    float BlockSum;                     // current 50 ms block (float: the ESP32 has no double FPU)
    uint32_t BlockSamples;
} SoundLoudness_t;

void SoundLoudness_Reset(SoundLoudness_t *pL, uint32_t Rate);
void SoundLoudness_Add(SoundLoudness_t *pL, const int16_t *pSamples, size_t Frames);
// Mono samples (counted as the same sound in both ears).
void SoundLoudness_AddMono(SoundLoudness_t *pL, const int16_t *pSamples, size_t Count);
// Loudness of what was added since the last take (INT32_MIN: only
// silence), then starts over (the filters keep going).
int32_t SoundLoudness_Take(SoundLoudness_t *pL);

// Game sound over Bluetooth, levelled like the music (when SOUND CHECK is
// MUSIC+GAME): measured as it plays, the level follows slowly, and a
// limiter stops it clipping. Bluetooth task only. Frames are stereo.
void SoundFx_ProcessGame(int16_t *pSamples, size_t Frames, uint32_t Rate);
void SoundFx_ResetGame(void);               // a new game: start from 0 dB
int32_t SoundFx_GameGainCentiDb(void);      // for the log
// Measured loudness in centi-dB (dBFS); INT32_MIN if nothing (or silence) was measured.
int32_t SoundLoudness_CentiDb(const SoundLoudness_t *pL);
// The gain that brings a song of this loudness to the target, clamped.
int32_t SoundFx_GainFor(int32_t LoudnessCentiDb);

// Speaker/wired headphones: how much to lower the music (Q15). The codec's
// volume wheel then adds up to +18 dB (WheelRaw is its register: 0 = +18 dB,
// 0.5 dB a step), and the FPGA mixes the game in before that. Normally
// HeadroomDb lower (12 dB), but never so loud that music and the game's
// loudest sound (GamePeak) clip together. That limit doesn't go below 18 dB.
enum { kSoundFx_GamePeak = 8192, kSoundFx_SafeHeadroomDb = 18 };
uint16_t SoundFx_SpeakerGainQ15(uint8_t HeadroomDb, uint8_t WheelRaw, uint16_t GamePeak);
// The timer's beeps on the speaker: their peak before the wheel, so that after
// it they are at kSoundFx_AlarmTop if there is room. (That is what the loudest
// game sound reaches at the wheel's top: nothing new for the speaker.)
enum { kSoundFx_AlarmTop = 22000 };
uint16_t SoundFx_AlarmPeak(uint8_t WheelRaw, uint16_t GamePeak);

// Key for the loudness cache: the song's path (case folded: FAT ignores case)
// and its size.
uint32_t SoundFx_SongKey(const char *pPath, uint32_t Size);
