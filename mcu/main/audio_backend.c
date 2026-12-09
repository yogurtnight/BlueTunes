#include "audio_backend.h"

#include "audio_out.h"
#include "audio_ui.h"
#include "bt_audio.h"
#include "music_player.h"

#include "esp_heap_caps.h"
#include "esp_log.h"

#include <assert.h>
#include <stdio.h>

static const char *TAG = "AudioBackend";

// The UI mirrors these enums by value.
_Static_assert((int)kAudioUI_BtOff == (int)kBtPower_Off && (int)kAudioUI_BtStopping == (int)kBtPower_Stopping,
               "BtPower and AudioUIBtPower must match");
_Static_assert((int)kAudioUI_LinkIdle == (int)kBtLink_Idle && (int)kAudioUI_LinkConnected == (int)kBtLink_Connected,
               "BtLink and AudioUILink must match");
_Static_assert((int)kAudioUI_MusicStopped == (int)kMusic_Stopped && (int)kAudioUI_MusicPaused == (int)kMusic_Paused,
               "MusicState and AudioUIMusicState must match");
_Static_assert((int)kAudioUI_NameLength == (int)kBtAudio_NameLength, "name lengths must match");

static void GetBtStatus(AudioUIBtStatus_t *pOut)
{
    BtAudioStatus_t S;
    BtAudio_GetStatus(&S);
    pOut->Power = (AudioUIBtPower_t)S.Power;
    pOut->Link = (AudioUILink_t)S.Link;
    pOut->HasSaved = S.HasSaved;
    snprintf(pOut->SavedName, sizeof(pOut->SavedName), "%s", S.SavedName);
    snprintf(pOut->Message, sizeof(pOut->Message), "%s", S.Message);
    pOut->NumFound = S.NumFound;
    pOut->Generation = S.Generation;
}

static void GetMusicStatus(AudioUIMusicStatus_t *pOut)
{
    MusicStatus_t S;
    MusicPlayer_GetStatus(&S);
    pOut->State = (AudioUIMusicState_t)S.State;
    snprintf(pOut->Title, sizeof(pOut->Title), "%s", S.Title);
    pOut->Track = S.Track;
    pOut->TrackCount = S.TrackCount;
    pOut->Elapsed_s = S.Elapsed_s;
    snprintf(pOut->Message, sizeof(pOut->Message), "%s", S.Message);
    pOut->Generation = S.Generation;
}

static void OnRemoteCommand(BtRemoteCommand_t Command)
{
    // AirPods: a press sends play or pause depending on what they think is
    // happening, so treat both as "toggle" when it makes sense.
    MusicStatus_t S;
    MusicPlayer_GetStatus(&S);
    switch (Command)
    {
        case kBtRemote_Play:
            if (S.State == kMusic_Paused) MusicPlayer_Resume();
            break;
        case kBtRemote_Pause:
            if (S.State == kMusic_Playing) MusicPlayer_Pause();
            break;
        case kBtRemote_PlayPause:
            MusicPlayer_TogglePause();
            break;
        case kBtRemote_Next:
            MusicPlayer_Next();
            break;
        case kBtRemote_Previous:
            MusicPlayer_Previous();
            break;
    }
}

static uint32_t FreeHeap(void)    { return (uint32_t)heap_caps_get_free_size(MALLOC_CAP_8BIT); }
static uint32_t MinFreeHeap(void) { return (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT); }
static uint32_t LargestBlock(void) { return (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT); }

static void SetVolume(uint8_t Volume) { AudioOut_SetVolume(Volume); }
static uint8_t GetVolume(void)        { return AudioOut_GetVolume(); }

esp_err_t AudioBackend_Init(void)
{
    esp_err_t Err;
    if ((Err = AudioOut_Init()) != ESP_OK) goto Fail;
    // Part 1: Bluetooth is the only output, so playback needs headphones.
    if ((Err = MusicPlayer_Init(BtAudio_IsReady)) != ESP_OK) goto Fail;
    if ((Err = BtAudio_Init(AudioOut_Read, AudioOut_IsActive, OnRemoteCommand)) != ESP_OK) goto Fail;

    static const AudioUIBackend_t Backend = {
        .GetBtStatus = GetBtStatus,
        .GetFoundName = BtAudio_GetFoundName,
        .SetBtEnabled = BtAudio_SetEnabled,
        .StartScan = BtAudio_StartScan,
        .PairFound = BtAudio_PairFound,
        .ConnectSaved = BtAudio_ConnectSaved,
        .Disconnect = BtAudio_Disconnect,
        .ForgetSaved = BtAudio_ForgetSaved,

        .GetMusicStatus = GetMusicStatus,
        .OpenLibrary = MusicPlayer_OpenCatalog,
        .NameAt = MusicPlayer_NameAt,
        .IsDirectory = MusicPlayer_IsDirectory,
        .Enter = MusicPlayer_Enter,
        .Parent = MusicPlayer_Parent,
        .AtRoot = MusicPlayer_AtRoot,
        .CloseLibrary = MusicPlayer_CloseCatalog,
        .PlayIndex = MusicPlayer_PlayIndex,
        .TogglePause = MusicPlayer_TogglePause,
        .Next = MusicPlayer_Next,
        .Stop = MusicPlayer_Stop,

        .GetLibraryErrno = MusicPlayer_LastErrno,
        .GetFreeHeap = FreeHeap,
        .GetMinFreeHeap = MinFreeHeap,
        .GetLargestFreeBlock = LargestBlock,

        .GetVolume = GetVolume,
        .SetVolume = SetVolume,
        .MaxVolume = kAudioOut_MaxVolume,
    };
    AudioUI_RegisterBackend(&Backend);
    return ESP_OK;

Fail:
    ESP_LOGE(TAG, "audio init failed: %s", esp_err_to_name(Err));
    return Err;
}

esp_err_t AudioBackend_RegisterConsoleCommands(void)
{
    esp_err_t Err = BtAudio_RegisterConsoleCommand();
    if (Err == ESP_OK) Err = MusicPlayer_RegisterConsoleCommand();
    return Err;
}
