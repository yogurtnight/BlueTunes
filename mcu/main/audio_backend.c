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

// Picking a song when the headphones aren't connected: turn Bluetooth on if
// needed and connect the saved headphones; the player starts as soon as
// they're ready. This is an explicit request, so like CONNECT it may take the
// headphones from another device.
static esp_err_t PlayIndex(size_t Index)
{
    if (!BtAudio_IsReady())
    {
        BtAudioStatus_t S;
        BtAudio_GetStatus(&S);
        if (!S.HasSaved)
        {
            MusicPlayer_SetMessage("PAIR HEADPHONES FIRST");
            return ESP_ERR_INVALID_STATE;
        }
        if (S.Power == kBtPower_Off || S.Power == kBtPower_Stopping) BtAudio_SetEnabled(true);
        if (S.Link != kBtLink_Connecting) BtAudio_ConnectSaved();   // queued after the enable
    }
    return MusicPlayer_PlayIndex(Index);
}

static uint32_t FreeHeap(void)    { return (uint32_t)heap_caps_get_free_size(MALLOC_CAP_8BIT); }
static uint32_t MinFreeHeap(void) { return (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT); }
static uint32_t LargestBlock(void) { return (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT); }

static void SetVolume(uint8_t Volume)
{
    AudioOut_SetVolume(Volume);
    BtAudio_SetHeadphoneVolume(Volume);
}

// Called by the Bluetooth stack for every block of audio it sends.
static void PullPcm(int16_t *pSamples, size_t Bytes)
{
    AudioOut_SetSoftwareVolume(!BtAudio_HeadphoneVolumeActive());
    AudioOut_Read(pSamples, Bytes);
}

void AudioBackend_OnVolumeWheel(uint8_t Percent)
{
    // The wheel is read continuously and jitters by a step now and then, so
    // only react to real movement. The first reading just sets the baseline:
    // the volume chosen in the menu stays until the wheel is turned.
    static int Baseline = -1;
    if (Percent > 100) Percent = 100;
    if (Baseline < 0) { Baseline = Percent; return; }
    if (Percent > Baseline - 3 && Percent < Baseline + 3) return;
    Baseline = Percent;
    const uint8_t Level = (uint8_t)((Percent * kAudioOut_MaxVolume + 50) / 100);
    if (Level == AudioOut_GetVolume()) return;
    if (AudioOut_IsVerbose()) printf("AUDIO volume wheel %u%% -> level %u\n", (unsigned)Percent, (unsigned)Level);
    AudioOut_SetVolumeUnsaved(Level);
    BtAudio_SetHeadphoneVolume(Level);
}
static uint8_t GetVolume(void)        { return AudioOut_GetVolume(); }

esp_err_t AudioBackend_Init(void)
{
    esp_err_t Err;
    if ((Err = AudioOut_Init()) != ESP_OK) goto Fail;
    // Part 1: Bluetooth is the only output, so playback needs headphones.
    if ((Err = MusicPlayer_Init(BtAudio_IsReady)) != ESP_OK) goto Fail;
    if ((Err = BtAudio_Init(PullPcm, AudioOut_IsActive, OnRemoteCommand)) != ESP_OK) goto Fail;
    BtAudio_SetHeadphoneVolume(AudioOut_GetVolume());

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
        .PlayIndex = PlayIndex,
        .TogglePause = MusicPlayer_TogglePause,
        .Next = MusicPlayer_Next,
        .Stop = MusicPlayer_Stop,

        .GetLibraryErrno = MusicPlayer_LastErrno,
        .GetFreeHeap = FreeHeap,
        .GetMinFreeHeap = MinFreeHeap,
        .GetLargestFreeBlock = LargestBlock,

        .GetAggressive = BtAudio_GetAggressive,
        .SetAggressive = BtAudio_SetAggressive,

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
