#pragma once

// Bluetooth audio output (A2DP source) for the Chromatic.
//
// The radio is completely off unless the user turns Bluetooth on from the
// AUDIO tab. While it is on, light sleep is inhibited (the ESP32 cannot sleep
// and keep a Bluetooth link alive with this firmware's sleep scheme), so it
// turns itself off again after a period with nothing playing.
//
// All Bluetooth stack calls are made from one internal task. The public
// functions below only post requests to that task, so they are safe to call
// from the menu (LVGL) task, console commands, or anywhere else.

#include "esp_err.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    kBtAudio_NameLength = 32,
    kBtAudio_MaxFound = 8,
    kBtAudio_MaxSaved = 6,      // remembered devices (headphones, speakers, car)
};

typedef enum BtPower {
    kBtPower_Off,
    kBtPower_Starting,
    kBtPower_On,
    kBtPower_Stopping,
} BtPower_t;

typedef enum BtLink {
    kBtLink_Idle,
    kBtLink_Scanning,
    kBtLink_Connecting,
    kBtLink_Connected,
} BtLink_t;

typedef struct BtAudioStatus {
    BtPower_t Power;
    BtLink_t Link;
    bool Streaming;                         // A2DP media channel is running
    bool HasSaved;                          // at least one device is remembered
    char SavedName[kBtAudio_NameLength];    // the current one: most recently used
    uint8_t NumSaved;                       // remembered devices, current first
    char Message[kBtAudio_NameLength];      // last notable event, for the UI
    uint8_t NumFound;                       // results of the last scan
    uint32_t Generation;                    // increments on every change
} BtAudioStatus_t;

// Commands the headphones can send (AirPods press = play/pause).
typedef enum BtRemoteCommand {
    kBtRemote_Play,
    kBtRemote_Pause,
    kBtRemote_PlayPause,
    kBtRemote_Next,
    kBtRemote_Previous,
} BtRemoteCommand_t;

typedef void (*BtRemoteHandler_t)(BtRemoteCommand_t Command);

// Fills Bytes bytes of 44.1 kHz, 16-bit, interleaved stereo PCM. Called from
// the Bluetooth stack's task; must not block.
typedef void (*BtPcmSource_t)(int16_t *pSamples, size_t Bytes);

// True when something wants to be heard (music playing, later game audio).
// Drives starting/suspending the stream and the idle auto-off.
typedef bool (*BtDemandFn_t)(void);

esp_err_t BtAudio_Init(BtPcmSource_t PcmSource, BtDemandFn_t Demand,
                       BtRemoteHandler_t RemoteHandler);

void BtAudio_SetEnabled(bool Enabled);
void BtAudio_StartScan(void);
void BtAudio_PairFound(uint8_t Index);
void BtAudio_ConnectSaved(void);
void BtAudio_Disconnect(void);
void BtAudio_ForgetSaved(void);

// Remembered devices, most recently used first (index 0 is the current one,
// the one CONNECT and the automatic reconnect try first).
bool BtAudio_GetSavedName(uint8_t Index, char Name[kBtAudio_NameLength]);
// Connects to a remembered device (dropping the one connected now) and makes
// it the current one.
void BtAudio_ConnectSavedAt(uint8_t Index);
// Forgets one remembered device (disconnecting it if it's connected).
void BtAudio_ForgetSavedAt(uint8_t Index);

void BtAudio_GetStatus(BtAudioStatus_t *pStatus);
bool BtAudio_GetFoundName(uint8_t Index, char Name[kBtAudio_NameLength]);

// True once the headphones are connected and can take audio.
bool BtAudio_IsReady(void);

// AGGRESSIVE (default on, saved): while Bluetooth is on, connect the saved
// headphones even if another device is using them, when Bluetooth turns on
// and again if another device takes them. Off: only reconnect when the
// Chromatic was the last device they used.
void BtAudio_SetAggressive(bool On);
bool BtAudio_GetAggressive(void);

// Headphone volume, 0..16. Headphones that support remote volume (AVRCP
// absolute volume; AirPods do) get their own volume set to this, so the audio
// itself can be sent at full level. Safe to call any time; remembered and
// applied when headphones connect.
void BtAudio_SetHeadphoneVolume(uint8_t Level);

// True while connected headphones handle volume themselves (see above).
bool BtAudio_HeadphoneVolumeActive(void);

esp_err_t BtAudio_RegisterConsoleCommand(void);
