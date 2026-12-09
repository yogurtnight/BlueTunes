#pragma once

// MP3 player. Music lives in the MUSIC folder at the top of the SD card
// (subfolders allowed). Playing a file queues every MP3 in that folder, in
// name order, starting from the chosen one.
//
// Decoded audio goes to audio_out at 44.1 kHz stereo. In part 1 the only
// output is Bluetooth, so playback needs connected headphones.

#include "esp_err.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MUSIC_ROOT "/sdcard/MUSIC"

typedef enum MusicState {
    kMusic_Stopped,
    kMusic_Playing,
    kMusic_Paused,
} MusicState_t;

typedef struct MusicStatus {
    MusicState_t State;
    char Title[64];         // current track file name without extension
    uint16_t Track;         // 1-based position in the folder
    uint16_t TrackCount;
    uint32_t Elapsed_s;
    char Message[32];       // last notable event, for the UI
    uint32_t Generation;    // increments on every change
} MusicStatus_t;

// Returns true when there is somewhere to send audio right now.
typedef bool (*MusicOutputReadyFn_t)(void);

esp_err_t MusicPlayer_Init(MusicOutputReadyFn_t OutputReady);

// Folder browsing for the menu. NameAt returns the raw file/folder name.
esp_err_t MusicPlayer_OpenCatalog(size_t *pCount);
const char *MusicPlayer_NameAt(size_t Index);
bool MusicPlayer_IsDirectory(size_t Index);
esp_err_t MusicPlayer_Enter(size_t Index, size_t *pCount);
esp_err_t MusicPlayer_Parent(size_t *pCount, size_t *pSelected);
bool MusicPlayer_AtRoot(void);
int MusicPlayer_LastErrno(void);    // errno from the last failed folder read, for diagnostics
void MusicPlayer_CloseCatalog(void);

// Starts playing catalog entry Index (must be a file) and the rest of its folder.
esp_err_t MusicPlayer_PlayIndex(size_t Index);

void MusicPlayer_TogglePause(void);
void MusicPlayer_Pause(void);
void MusicPlayer_Resume(void);
void MusicPlayer_Next(void);
void MusicPlayer_Previous(void);
void MusicPlayer_Stop(void);

void MusicPlayer_GetStatus(MusicStatus_t *pStatus);

// Shows a message in the music status line (e.g. why a song didn't start).
void MusicPlayer_SetMessage(const char *pMessage);

esp_err_t MusicPlayer_RegisterConsoleCommand(void);
