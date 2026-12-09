#pragma once

// AUDIO menu tab: Bluetooth headphones and the MP3 player.
//
// Like the BACKUPS tab, the UI talks to the firmware through a table of
// function pointers registered at start-up, so this component doesn't depend
// on the Bluetooth stack or the SD card code.

#include "esp_err.h"
#include "osd_shared.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { kAudioUI_NameLength = 32 };

typedef enum {
    kAudioUI_BtOff,
    kAudioUI_BtStarting,
    kAudioUI_BtOn,
    kAudioUI_BtStopping,
} AudioUIBtPower_t;

typedef enum {
    kAudioUI_LinkIdle,
    kAudioUI_LinkScanning,
    kAudioUI_LinkConnecting,
    kAudioUI_LinkConnected,
} AudioUILink_t;

typedef enum {
    kAudioUI_MusicStopped,
    kAudioUI_MusicPlaying,
    kAudioUI_MusicPaused,
} AudioUIMusicState_t;

typedef struct {
    AudioUIBtPower_t Power;
    AudioUILink_t Link;
    bool HasSaved;
    char SavedName[kAudioUI_NameLength];
    char Message[kAudioUI_NameLength];
    uint8_t NumFound;
    uint32_t Generation;
} AudioUIBtStatus_t;

typedef struct {
    AudioUIMusicState_t State;
    char Title[64];
    uint16_t Track;
    uint16_t TrackCount;
    uint32_t Elapsed_s;
    char Message[kAudioUI_NameLength];
    uint32_t Generation;
} AudioUIMusicStatus_t;

typedef struct AudioUIBackend {
    // Bluetooth
    void (*GetBtStatus)(AudioUIBtStatus_t *pStatus);
    bool (*GetFoundName)(uint8_t Index, char Name[kAudioUI_NameLength]);
    void (*SetBtEnabled)(bool Enabled);
    void (*StartScan)(void);
    void (*PairFound)(uint8_t Index);
    void (*ConnectSaved)(void);
    void (*Disconnect)(void);
    void (*ForgetSaved)(void);

    // Music library and playback
    void (*GetMusicStatus)(AudioUIMusicStatus_t *pStatus);
    esp_err_t (*OpenLibrary)(size_t *pCount);
    const char *(*NameAt)(size_t Index);
    bool (*IsDirectory)(size_t Index);
    esp_err_t (*Enter)(size_t Index, size_t *pCount);
    esp_err_t (*Parent)(size_t *pCount, size_t *pSelected);
    bool (*AtRoot)(void);
    void (*CloseLibrary)(void);
    esp_err_t (*PlayIndex)(size_t Index);
    void (*TogglePause)(void);
    void (*Next)(void);
    void (*Stop)(void);

    // Diagnostics
    int (*GetLibraryErrno)(void);
    uint32_t (*GetFreeHeap)(void);          // bytes free now
    uint32_t (*GetMinFreeHeap)(void);       // lowest since boot
    uint32_t (*GetLargestFreeBlock)(void);  // biggest single allocation possible

    // GAME SOUND: game audio to the headphones (speaker muted) or the speaker
    bool (*GetGameToHeadphones)(void);
    void (*SetGameToHeadphones)(bool On);
    bool (*IsSpeakerLinkAvailable)(void);   // FPGA with the audio link (18.39+)

    // AGGRESSIVE: take the headphones whenever Bluetooth is on
    bool (*GetAggressive)(void);
    void (*SetAggressive)(bool On);

    // Volume
    uint8_t (*GetVolume)(void);
    void (*SetVolume)(uint8_t Volume);
    uint8_t MaxVolume;
} AudioUIBackend_t;

void AudioUI_RegisterBackend(const AudioUIBackend_t *pBackend);

OSD_Result_t AudioUI_Draw(void *pArg);
OSD_Result_t AudioUI_OnButton(Button_t Button, ButtonState_t State, void *pArg);
OSD_Result_t AudioUI_OnTransition(void *pArg);
