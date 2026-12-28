#include "audio_backend.h"

#include "audio_out.h"
#include "audio_ui.h"
#include "bt_audio.h"
#include "button.h"
#include "fpga_audio.h"
#include "fpga_tx.h"
#include "id3.h"
#include "library.h"
#include "song_quiz.h"
#include "music_player.h"
#include "playlists.h"
#include "sd_card.h"
#include "sound_fx.h"

#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include "nvs.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    kRoute_ms = 250,
    kTxIdleStop_ms = 3000,      // speaker link stays up briefly after music stops
    kWaitForHeadphones_ms = 50000,
};

static const char *const kNvsNamespace = "cm_audio";
static const char *const kNvsKeyGameToHeadphones = "game_bt";
static const char *const kNvsKeyMuteGame = "mute_game";
// SOUND screen
static const char *const kNvsKeySoundCheck = "snd_chk";
static const char *const kNvsKeyEq = "eq";
static const char *const kNvsKeyMono = "mono";
static const char *const kNvsKeySpeed = "speed_pm";      // 1000 = normal
static const char *const kNvsKeyOldSpeed = "speed";     // percent (up to 0.2; left alone)
static const char *const kNvsKeyGameCut = "game_cut";
static const char *const kNvsKeyAutoPause = "auto_pause";

static volatile bool GameToHeadphones = true;   // AUDIO > GAME SOUND
static volatile bool MuteGameSetting = true;    // AUDIO > MUTE GAME (while music plays)
static volatile bool GameMutedForMusic;
// AUTO-PAUSE: music pauses when wired headphones are pulled out or Bluetooth
// disconnects, instead of carrying on through the speaker.
static volatile bool AutoPause;
static volatile int64_t AutoPausedAt;   // when it last did (0: never)
enum { kAutoPauseGuard_ms = 5000 };
static volatile bool GameStopRequested;         // MUSIC MODE open or locked (audio_ui)
// Bluetooth game sound is switched off (and its buffer freed) while music
// starts and plays with MUTE GAME on: the game is silent then anyway, and with
// Bluetooth on there isn't memory for both. Back when music pauses or stops.
static volatile bool GameParked;
static volatile int64_t GameParkedAt;
static int64_t GameRetryAt;                     // after a failed game start
enum { kGameParkGrace_ms = 4000, kGameRetry_ms = 5000, kGameUnparkAfter_ms = 1500, kGameAfterStream_ms = 4000,
       kGameMinFree = 20 * 1024 };      // free RAM needed to start game sound while
                                        // paused music still holds its buffers
static uint16_t SentGameControl = 0xFFFF;   // not a real value: the first check always sends
static portMUX_TYPE GameControlLock = portMUX_INITIALIZER_UNLOCKED;
static volatile bool GameMuteBit;
static volatile bool GameSilenced;          // HOME: the built-in ROM makes no sound
static volatile bool GameHeld;              // no game running (boot menu, EXIT GAME)
static volatile int8_t HoldSupport = -1;    // FPGA can hold the game: -1 not known yet, 0 no, 1 yes
static volatile bool GbModeSupport;         // FPGA 18.41+: GAME BOY MODE for cartridges
static volatile bool GbModeBoot;            // the next boot is in GAME BOY MODE
// SOUND CHECK on the speaker/wired headphones (FPGA 18.42+): the game's sound
// is mixed with the music inside the FPGA, so it can't be measured here; the
// FPGA lowers it by GameCutSetting 6 dB steps instead, down to the music's
// level ("audio gamecut <dB>"). When the game comes back after music it
// starts at the bottom (-18 dB) and rises a step at a time, so it never jumps
// in loud.
// 3 (18 dB): by ear, a game unprocessed is about as loud as the music on
// Bluetooth, and the speaker's music is 15 dB lower (headroom 18, +3 boost).
// FPGA 18.50+: speaker music is 6 dB louder, so the game a step less lowered.
enum { kGameCutDefault = 3, kGameCutStep_ms = 700 };
static volatile bool GameCutSupport;
static volatile bool LoudSpeaker;           // FPGA 18.50+: its webcam mix expects the louder music
static volatile bool SaveMessageSupport;    // FPGA 18.48+
static volatile SaveMessage_t SaveMessage;
static uint8_t GameCutSetting = kGameCutDefault;
static volatile uint8_t GameCut = kGameCtl_CutMax;      // now
static int64_t GameCutStepAt;
static void SendGameControl(void);
static volatile bool SpeakerMuted;              // game sound is on the headphones
static volatile bool WaitForHeadphones;         // a song was picked to connect them
// AirPods pause the music when they leave your ears, and then disconnect when
// they go in the case. Music should carry on through the speaker after a
// disconnect, so a pause from the headphones followed by their disconnect
// within this window is undone (not when you turned Bluetooth off or
// disconnected them yourself).
enum { kIgnorePauseWindow_ms = 20000 };
static volatile int64_t HeadphonePauseAt;       // 0: the last pause wasn't theirs
static volatile int64_t LocalDisconnectAt;
static int64_t WaitSince;
static int64_t MusicStoppedSince;
static TimerHandle_t RouteTimer;

static const char *TAG = "AudioBackend";

// The UI mirrors these enums by value.
_Static_assert((int)kAudioUI_BtOff == (int)kBtPower_Off && (int)kAudioUI_BtStopping == (int)kBtPower_Stopping,
               "BtPower and AudioUIBtPower must match");
_Static_assert((int)kAudioUI_LinkIdle == (int)kBtLink_Idle && (int)kAudioUI_LinkConnected == (int)kBtLink_Connected,
               "BtLink and AudioUILink must match");
_Static_assert((int)kAudioUI_MusicStopped == (int)kMusic_Stopped && (int)kAudioUI_MusicPaused == (int)kMusic_Paused,
               "MusicState and AudioUIMusicState must match");
_Static_assert((int)kAudioUI_NameLength == (int)kBtAudio_NameLength, "name lengths must match");
_Static_assert(AUDIO_UI_START_ANY == MUSIC_START_ANY, "start-anywhere values must match");

static void GetBtStatus(AudioUIBtStatus_t *pOut)
{
    BtAudioStatus_t S;
    BtAudio_GetStatus(&S);
    pOut->Power = (AudioUIBtPower_t)S.Power;
    pOut->Link = (AudioUILink_t)S.Link;
    pOut->HasSaved = S.HasSaved;
    snprintf(pOut->SavedName, sizeof(pOut->SavedName), "%s", S.SavedName);
    pOut->NumSaved = S.NumSaved;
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
    snprintf(pOut->Artist, sizeof(pOut->Artist), "%s", S.Artist);
    snprintf(pOut->Album, sizeof(pOut->Album), "%s", S.Album);
    pOut->Track = S.Track;
    pOut->TrackCount = S.TrackCount;
    pOut->Elapsed_s = S.Elapsed_s;
    pOut->Duration_s = S.Duration_s;
    snprintf(pOut->Message, sizeof(pOut->Message), "%s", S.Message);
    snprintf(pOut->Source, sizeof(pOut->Source), "%s", S.Source);
    pOut->Shuffle = S.Shuffle;
    pOut->Generation = S.Generation;
}

static void OnRemoteCommand(BtRemoteCommand_t Command)
{
    // AirPods: a press sends play or pause depending on what they think is
    // happening, so treat both as "toggle" when it makes sense.
    MusicStatus_t S;
    MusicPlayer_GetStatus(&S);
    // AUTO-PAUSE: headphones may still send a button while they disconnect.
    // Those mustn't start the music again on the speaker.
    const bool Leaving = AutoPause && (!BtAudio_IsReady() ||
        (AutoPausedAt != 0 && esp_timer_get_time() - AutoPausedAt < (int64_t)kAutoPauseGuard_ms * 1000));
    if (Leaving && S.State == kMusic_Paused &&
        (Command == kBtRemote_Play || Command == kBtRemote_Pause || Command == kBtRemote_PlayPause))
    {
        printf("AUDIO auto-pause: headphones button ignored, they're disconnecting\n");
        return;
    }
    if (MusicPlayer_IsAlarmOn() && !BtAudio_IsReady())
    {
        printf("AUDIO alarm: headphones button ignored, they're disconnecting\n");
        return;
    }
    // Any button on them ends the alarm, and does nothing else.
    if (MusicPlayer_IsAlarmOn())
    {
        MusicPlayer_SetAlarm(false);
        return;
    }
    switch (Command)
    {
        case kBtRemote_Play:
            if (S.State == kMusic_Paused) MusicPlayer_Resume();
            break;
        case kBtRemote_Pause:
            if (S.State == kMusic_Playing)
            {
                HeadphonePauseAt = esp_timer_get_time();
                MusicPlayer_Pause();
            }
            // Paused music while game sound keeps the stream going: the
            // AirPods hear audio, think it's playing and send pause again on
            // the next squeeze. That squeeze means "play".
            else if (S.State == kMusic_Paused) MusicPlayer_Resume();
            break;
        case kBtRemote_PlayPause:
            if (S.State == kMusic_Playing) HeadphonePauseAt = esp_timer_get_time();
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

// Picking a song when the headphones aren't connected:
//  - play through the speaker / headphone jack right away. With Bluetooth on
//    the remembered headphones are called meanwhile, and the music moves over
//    if they connect. An explicit request, so like CONNECT it may take them
//    from another device.
//  - no speaker link (FPGA before 18.39): connect them, and start as soon as
//    they're ready.
static esp_err_t PrepareOutput(void)
{
    WaitForHeadphones = false;
    if (!BtAudio_IsReady())
    {
        BtAudioStatus_t S;
        BtAudio_GetStatus(&S);
        const bool BtOn = S.Power == kBtPower_On || S.Power == kBtPower_Starting;
        const bool Speaker = FpgaAudio_IsAvailable();
        if (Speaker)
        {
            if (S.HasSaved && S.Power == kBtPower_On && S.Link == kBtLink_Idle) BtAudio_ConnectSaved();
        }
        else if (S.HasSaved)
        {
            if (!BtOn) BtAudio_SetEnabled(true);
            if (S.Link != kBtLink_Connecting) BtAudio_ConnectSaved();   // queued after the enable
            WaitForHeadphones = true;
            WaitSince = esp_timer_get_time();
        }
        else
        {
            MusicPlayer_SetMessage("Pair headphones first");
            return ESP_ERR_INVALID_STATE;
        }
    }
    return ESP_OK;
}

// Every song in a folder and the folders in it, random order. NULL: all music.
static esp_err_t ShuffleFolder(const char *pDir, size_t *pSongs)
{
    const esp_err_t Result = PrepareOutput();
    return Result == ESP_OK ? MusicPlayer_ShuffleFolder(pDir, pSongs) : Result;
}

static esp_err_t PlayIndex(size_t Index)
{
    const esp_err_t Result = PrepareOutput();
    return Result == ESP_OK ? MusicPlayer_PlayIndex(Index) : Result;
}

// The open playlist's song titles (from the tags), read when it opens, packed
// into 2 KB chunks. Freed while the menu is closed (ReleaseSongTitles) and
// read again when the playlist is shown. Menu task only.
enum { kTitleChunk = 2048 };
typedef struct TitleChunk {
    struct TitleChunk *pNext;
    size_t Used;
    char Data[kTitleChunk];
} TitleChunk_t;
static const char **PlTitles;
static size_t PlTitleCount;
static TitleChunk_t *PlTitleText;
static bool PlTitlesWanted;         // a playlist is open: titles should be there

static void FreePlaylistTitles(void)
{
    free(PlTitles);
    PlTitles = NULL;
    PlTitleCount = 0;
    while (PlTitleText != NULL)
    {
        TitleChunk_t *pNext = PlTitleText->pNext;
        free(PlTitleText);
        PlTitleText = pNext;
    }
}

static const char *AddTitle(const char *pTitle)
{
    const size_t Length = strlen(pTitle) + 1;
    if (Length > kTitleChunk) return NULL;
    if (PlTitleText == NULL || PlTitleText->Used + Length > kTitleChunk)
    {
        TitleChunk_t *pChunk = malloc(sizeof(TitleChunk_t));
        if (pChunk == NULL) return NULL;
        pChunk->pNext = PlTitleText;
        pChunk->Used = 0;
        PlTitleText = pChunk;
    }
    char *p = PlTitleText->Data + PlTitleText->Used;
    memcpy(p, pTitle, Length);
    PlTitleText->Used += Length;
    return p;
}

static void LoadPlaylistTitles(void)
{
    FreePlaylistTitles();
    const size_t Count = Playlists_SongCount();
    if (!Playlists_IsOpen() || Count == 0) return;
    PlTitles = calloc(Count, sizeof(char *));
    Id3Tags_t *pTags = malloc(sizeof(Id3Tags_t));
    sdmmc_card_t *pCard = NULL;
    if (PlTitles != NULL && pTags != NULL && SDCard_Mount(&pCard) == ESP_OK)
    {
        PlTitleCount = Count;
        const int64_t Start_us = esp_timer_get_time();
        for (size_t k = 0; k < Count; ++k)
        {
            char Path[400];
            const char *pSong = Playlists_SongAt(k);
            if (pSong == NULL || snprintf(Path, sizeof(Path), "%s/%s", PLAYLISTS_ROOT, pSong) >= (int)sizeof(Path)) continue;
            if (heap_caps_get_free_size(MALLOC_CAP_8BIT) < 24 * 1024) break;    // keep a reserve: file names shown
            if (Id3_ReadPath(Path, pTags, true) && pTags->Title[0] != '\0') PlTitles[k] = AddTitle(pTags->Title);
        }
        (void)SDCard_Unmount(pCard);
        printf("MUSIC playlist tags: %u songs, %lu ms\n", (unsigned)Count,
               (unsigned long)((esp_timer_get_time() - Start_us) / 1000));
    }
    else
    {
        free(PlTitles);
        PlTitles = NULL;
    }
    free(pTags);
}

static esp_err_t OpenPlaylist(size_t Index, size_t *pCount)
{
    FreePlaylistTitles();
    const esp_err_t Result = Playlists_Open(Index, pCount);
    PlTitlesWanted = Result == ESP_OK;
    if (PlTitlesWanted) LoadPlaylistTitles();
    return Result;
}

static const char *PlaylistSongTitle(size_t Song)
{
    if (PlTitlesWanted && PlTitles == NULL && Playlists_IsOpen()) LoadPlaylistTitles();   // freed meanwhile
    PlTitlesWanted = PlTitles != NULL;      // don't retry a failed read on every row
    return (Song < PlTitleCount && Song < Playlists_SongCount()) ? PlTitles[Song] : NULL;
}

static void ReleaseSongTitles(void)
{
    const bool Had = PlTitles != NULL;
    FreePlaylistTitles();
    PlTitlesWanted = Had;
}

static esp_err_t RemoveFromPlaylist(size_t Song)
{
    const esp_err_t Result = Playlists_RemoveSong(Song);
    if (Result == ESP_OK && Song < PlTitleCount)
    {
        memmove(&PlTitles[Song], &PlTitles[Song + 1], (PlTitleCount - Song - 1) * sizeof(char *));
        --PlTitleCount;
    }
    return Result;
}

static void ClosePlaylist(void)
{
    Playlists_Close();
    FreePlaylistTitles();
    PlTitlesWanted = false;
}

// Plays the playlist open in the menu, from song Song (or from the top).
static esp_err_t PlayPlaylist(size_t Song, bool Shuffle)
{
    esp_err_t Result = PrepareOutput();
    if (Result != ESP_OK) return Result;
    char **ppSongs = NULL;
    size_t Count = 0;
    if ((Result = Playlists_CopySongs(&ppSongs, &Count)) != ESP_OK) return Result;
    char Name[kAudioUI_NameLength];
    const char *pName = Playlists_NameAt(Playlists_OpenIndex());
    snprintf(Name, sizeof(Name), "%s", pName != NULL ? pName : "Playlist");
    return MusicPlayer_PlayList(PLAYLISTS_ROOT, ppSongs, Count, Song, Name, Shuffle);
}

// The song lists by artist, album, genre and year.
_Static_assert((int)kAudioUI_BrowseYears == (int)kLibView_Years && (int)kAudioUI_BrowseFailed == (int)kLibrary_Failed,
               "the menu's lists are the library's");

static void BrowseOpen(AudioUIBrowse_t View) { Library_Open((LibraryView_t)View); }

static AudioUIBrowseState_t BrowseState(uint32_t *pDone, uint32_t *pTotal, esp_err_t *pError)
{
    return (AudioUIBrowseState_t)Library_GetState(pDone, pTotal, pError);
}

static esp_err_t BrowsePlay(size_t Index, bool Shuffle, size_t *pSongs)
{
    LibraryQueue_t Queue;
    size_t Start;
    char Source[kAudioUI_NameLength];
    esp_err_t Result = Library_GetQueue(Index, &Queue, &Start, Source, sizeof(Source));
    if (Result == ESP_OK) Result = PrepareOutput();
    if (Result != ESP_OK) return Result;
    *pSongs = Queue.Count;
    return MusicPlayer_PlayLibrary(&Queue, Shuffle ? MUSIC_START_ANY : Start, Source, Shuffle);
}

static AudioUIOutput_t GetOutput(void)
{
    switch (AudioOut_GetSink())
    {
        case kAudioSink_Bluetooth: return kAudioUI_OutputHeadphones;
        case kAudioSink_Fpga:      return kAudioUI_OutputSpeaker;
        default:                   return kAudioUI_OutputNone;
    }
}

// MUSIC MODE's lock: a stray MENU press closed the menu; open it again (the
// same pulse the FPGA uses to toggle it, see RomBrowser_CloseMenu).
static void ReopenMenu(void)
{
    (void)FPGA_Tx_PulseButtons(kButtonBits_MenuEnAlt);
}

// Whether the player has somewhere to send music right now.
static bool OutputReady(void)
{
    if (BtAudio_IsReady()) return true;
    if (WaitForHeadphones) return false;        // the player waits for them
    return FpgaAudio_IsAvailable();
}

// Whether the Bluetooth stream should run.
static bool BtDemand(void)
{
    return AudioOut_IsActive() || (FpgaAudio_RxRunning() && AudioOut_GameActive());
}

uint16_t AudioBackend_SysCtlBits(void)
{
    return (uint16_t)(FpgaAudio_SysCtlBits() | (SpeakerMuted ? 1u : 0u));
}

void AudioBackend_PrintDiag(const char *pPrefix)
{
    MusicStatus_t M;
    MusicPlayer_GetStatus(&M);
    char Buffers[96];
    AudioOut_DescribeBuffers(Buffers, sizeof(Buffers));
    static const char *const kStates[] = { "stopped", "playing", "paused" };
    printf("%s music=%s bt=%d game_rx=%d spk_tx=%d parked=%d %s free=%u largest=%u\n", pPrefix,
           (unsigned)M.State < 3 ? kStates[M.State] : "?", (int)BtAudio_IsReady(),
           (int)FpgaAudio_RxRunning(), (int)FpgaAudio_TxRunning(), (int)GameParked, Buffers,
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
}

// Disconnecting on purpose (settings): a pause from the headphones just before
// stays a pause.
static void SetBtEnabled(bool Enabled)
{
    if (!Enabled) LocalDisconnectAt = esp_timer_get_time();
    BtAudio_SetEnabled(Enabled);
}
static void Disconnect(void)
{
    LocalDisconnectAt = esp_timer_get_time();
    BtAudio_Disconnect();
}
static void ForgetSaved(void)
{
    LocalDisconnectAt = esp_timer_get_time();
    BtAudio_ForgetSaved();
}
static void ForgetSavedAt(uint8_t Index)
{
    LocalDisconnectAt = esp_timer_get_time();
    BtAudio_ForgetSavedAt(Index);
}

// Decides where sound goes; runs every kRoute_ms (timer task).
static void Route(TimerHandle_t Timer)
{
    (void)Timer;
    const bool Headphones = BtAudio_IsReady();
    const bool Link = FpgaAudio_IsAvailable();
    const int64_t Now = esp_timer_get_time();

    if (WaitForHeadphones && (Headphones || Now - WaitSince > (int64_t)kWaitForHeadphones_ms * 1000))
        WaitForHeadphones = false;

    MusicStatus_t M;
    MusicPlayer_GetStatus(&M);

    // Music: headphones if connected, else the speaker link.
    const AudioSink_t Want = Headphones ? kAudioSink_Bluetooth : Link ? kAudioSink_Fpga : kAudioSink_None;
    const AudioSink_t Was = AudioOut_GetSink();
    // AUTO-PAUSE: pause first and switch to the speaker once the music is
    // quiet, so none of it slips out there.
    static uint8_t PauseChecks;
    bool HoldSink = false;
    if (Was == kAudioSink_Bluetooth && Want != Was && PauseChecks == 0)
        printf("AUDIO Bluetooth lost: auto-pause %s, music state %d\n", AutoPause ? "on" : "off", (int)M.State);
    // (Not the timer's alarm: it has to go on, through the speaker.)
    if (AutoPause && Was == kAudioSink_Bluetooth && Want != Was && M.State == kMusic_Playing && PauseChecks < 8 &&
        !MusicPlayer_IsAlarmAlone())
    {
        if (PauseChecks++ == 0)
        {
            printf("AUDIO headphones gone: music paused\n");
            AutoPausedAt = Now;
            MusicPlayer_Pause();
        }
        HoldSink = true;
    }
    else PauseChecks = 0;
    if (Want != Was && !HoldSink)
    {
        // Headphones went away mid-song: the music carries on through the
        // speaker (the player follows the new output's rate by itself).
        if (Was == kAudioSink_Bluetooth && M.State == kMusic_Playing)
            printf("AUDIO headphones gone: music continues on the speaker\n");
        AudioOut_SetSink(Want);
        // Headphones connected mid-song: their stream first, game sound after.
        if (Want == kAudioSink_Bluetooth && M.State == kMusic_Playing)
        {
            printf("AUDIO headphones connected: music moves to them\n");
            GameRetryAt = Now + (int64_t)kGameAfterStream_ms * 1000;
        }
        if (!AutoPause && Was == kAudioSink_Bluetooth && M.State == kMusic_Paused && HeadphonePauseAt != 0 &&
            Now - HeadphonePauseAt < (int64_t)kIgnorePauseWindow_ms * 1000 &&
            (LocalDisconnectAt == 0 || Now - LocalDisconnectAt > (int64_t)kIgnorePauseWindow_ms * 1000))
        {
            printf("AUDIO headphones paused, then disconnected: music continues on the speaker\n");
            MusicPlayer_Resume();
        }
        HeadphonePauseAt = 0;
    }

    // The speaker link runs while music is playing or paused (it is started
    // on demand by the first write), and stops a little after it stops.
    if (M.State == kMusic_Playing && HeadphonePauseAt != 0 &&
        Now - HeadphonePauseAt > 2000 * 1000) HeadphonePauseAt = 0;    // resumed since
    if (M.State != kMusic_Stopped) MusicStoppedSince = 0;
    else if (MusicStoppedSince == 0) MusicStoppedSince = Now;
    const bool TxStale = Want != kAudioSink_Fpga ||
                         (MusicStoppedSince != 0 && Now - MusicStoppedSince > (int64_t)kTxIdleStop_ms * 1000);
    if (FpgaAudio_TxRunning() && TxStale) FpgaAudio_StopTx();

    // Game sound: to the headphones (speaker muted) when chosen.
    // Back on once the music has been paused or stopped for a moment (not
    // just between two songs), and only if that leaves Bluetooth enough
    // memory: with too little, it stops reacting (volume) and breaks up.
    static int64_t NotPlayingSince;
    if (M.State == kMusic_Playing) NotPlayingSince = 0;
    else if (NotPlayingSince == 0) NotPlayingSince = Now;
    // MUTE GAME: music that starts without the player's start-up hook (a new
    // song picked while paused) found game sound still running; park it now,
    // as the hook would have, so its buffer goes back and the game gets the
    // big one again when the music pauses. Also when headphones connect
    // mid-song: game sound mustn't start just to be stopped again.
    if (!GameParked && MuteGameSetting && Headphones && GameToHeadphones && M.State == kMusic_Playing)
    {
        GameParkedAt = Now;
        GameParked = true;
        printf("AUDIO game sound off while music plays (MUTE GAME is on)\n");
    }
    if (GameParked && (!MuteGameSetting || !Headphones ||
                       (NotPlayingSince != 0 && Now - NotPlayingSince > (int64_t)kGameUnparkAfter_ms * 1000 &&
                        Now - GameParkedAt > (int64_t)kGameParkGrace_ms * 1000)))
    {
        GameParked = false;
        printf("AUDIO game sound back on\n");
    }
    const bool Game = Headphones && Link && GameToHeadphones && !GameParked;
    if (Game && !FpgaAudio_RxRunning() && Now >= GameRetryAt && M.State == kMusic_Paused &&
        heap_caps_get_free_size(MALLOC_CAP_8BIT) < kGameMinFree)
    {
        printf("AUDIO game sound waits for memory (free=%u, needs %u)\n",
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT), (unsigned)kGameMinFree);
        GameRetryAt = Now + (int64_t)kGameRetry_ms * 1000;
    }
    if (Game && !FpgaAudio_RxRunning() && Now >= GameRetryAt)
    {
        esp_err_t GameErr = AudioOut_StartGame();
        if (GameErr == ESP_OK) GameErr = FpgaAudio_StartRx(AudioOut_WriteGame);
        if (GameErr != ESP_OK)
        {
            printf("AUDIO game sound can't start (%s), trying again in %d s\n", esp_err_to_name(GameErr),
                   kGameRetry_ms / 1000);
            GameRetryAt = Now + (int64_t)kGameRetry_ms * 1000;
        }
    }
    else if (!Game && FpgaAudio_RxRunning())
    {
        FpgaAudio_StopRx();
        AudioOut_StopGame();
    }
    if (GameParked && !FpgaAudio_RxRunning()) AudioOut_FreeGame();
    // Game sound running on a small RAM buffer while the music (paused or
    // stopped for a moment) keeps the big IRAM one: swap (small buffers
    // warp Bluetooth game sound).
    if (FpgaAudio_RxRunning() && NotPlayingSince != 0 &&
        Now - NotPlayingSince > (int64_t)kGameUnparkAfter_ms * 1000)
        (void)AudioOut_UpgradeGame();
    // MUTE GAME: silence the game while music plays; it comes back as soon as
    // the music is paused or stopped. Headphones: muted here and on the
    // speaker. Speaker: needs the FPGA's packet 0x11 (below), since music and
    // game are mixed inside the FPGA. The wheel keeps setting the volume.
    const bool MuteGame = MuteGameSetting && M.State == kMusic_Playing && Want == kAudioSink_Bluetooth;
    if (MuteGame != GameMutedForMusic)
    {
        GameMutedForMusic = MuteGame;
        AudioOut_SetGameMuted(MuteGame);
    }

    const bool Mute = (Game && FpgaAudio_RxRunning()) || MuteGame ||
                      (GameParked && Headphones && GameToHeadphones);
    if (Mute != SpeakerMuted)
    {
        SpeakerMuted = Mute;
        FPGA_Tx_SendSysCtl();
    }

    // Audio mod FPGA packet 0x11: it can mute just the game inside the FPGA,
    // so MUTE GAME also works when the music plays on the speaker (where
    // music and game are mixed in the FPGA). FPGAs without it ignore the packet.
    // Bit 1 holds the game (boot menu, EXIT GAME) on FPGA 18.40+. Nothing is
    // sent before the FPGA's version is known: an 18.40 FPGA starts with the
    // game held and lets it go at the first packet.
    (void)GameStopRequested;
    // The timer's alarm on the speaker: also without MUTE GAME, so there's room for it.
    const bool SpeakerAlarm = MusicPlayer_IsAlarmOn() && Want == kAudioSink_Fpga && !AudioOut_HeadphoneJack();
    AudioOut_SetSpeakerAlarm(SpeakerAlarm);
    GameMuteBit = (MuteGameSetting && M.State == kMusic_Playing && Want != kAudioSink_None) || SpeakerAlarm;

    // Game level on the speaker (see GameCutSetting): fade it back in
    // after music, otherwise hold it at the setting.
    // Wired headphones: the music is 3 dB louder there, so the game one step
    // (6 dB) less lowered, to stay level with it.
    uint8_t CutTarget = SoundFx_GetGameSoundCheck() ? GameCutSetting : 0;
    if (CutTarget > 0 && LoudSpeaker) --CutTarget;
    if (CutTarget > 0 && AudioOut_HeadphoneJack()) --CutTarget;
    if (!GameCutSupport) GameCut = 0;
    else if (GameMuteBit || GameSilenced || GameHeld)
    {
        GameCut = kGameCtl_CutMax;                  // silent now: come back quietly
        GameCutStepAt = Now;
    }
    else if (GameCut > CutTarget && Now - GameCutStepAt >= (int64_t)kGameCutStep_ms * 1000)
    {
        --GameCut;
        GameCutStepAt = Now;
    }
    else if (GameCut < CutTarget) GameCut = CutTarget;
    // How loud the game can be next to the music there. The louder music is
    // for wired headphones, and for the speaker with SOUND CHECK: without it,
    // loud songs are at full level already and distorted on the speaker.
    AudioOut_SetSpeakerMix(LoudSpeaker && (AudioOut_HeadphoneJack() || SoundFx_GetSoundCheck()), GameMuteBit || GameSilenced || GameHeld || SpeakerMuted
                                        ? 0 : (uint16_t)(kSoundFx_GamePeak >> GameCut));
    SendGameControl();
}

// Sends packet 0x11 if it changed (or was never sent). Any task.
static void SendGameControl(void)
{
    if (HoldSupport < 0) return;            // FPGA version not known yet
    uint16_t Control = (GameMuteBit || GameSilenced) ? kGameCtl_Mute : 0;
    if (HoldSupport > 0 && GameHeld) Control |= kGameCtl_Hold;
    if (GbModeSupport && GbModeBoot) Control |= kGameCtl_GbMode;
    if (GameCutSupport) Control |= (uint16_t)(GameCut << kGameCtl_CutShift);
    if (SaveMessageSupport) Control |= (uint16_t)(SaveMessage << kGameCtl_SaveShift);
    portENTER_CRITICAL(&GameControlLock);
    const bool Changed = Control != SentGameControl;
    SentGameControl = Control;
    portEXIT_CRITICAL(&GameControlLock);
    // Not sent yet (start-up): the routing timer tries again.
    if (Changed && !FPGA_Tx_SetGameControl(Control)) SentGameControl = 0xFFFF;
}

bool AudioBackend_IsGameHeld(void)
{
    return HoldSupport > 0 && GameHeld;
}

bool AudioBackend_CanHoldGame(void)
{
    return HoldSupport > 0;
}

bool AudioBackend_CanBootGbMode(void)
{
    return GbModeSupport;
}

void AudioBackend_SetGbModeBoot(bool On)
{
    if (On && !GbModeSupport) return;
    if (On != GbModeBoot) printf("GAME next boot: %s\n", On ? "GAME BOY MODE" : "normal");
    GbModeBoot = On;
    SendGameControl();
}

void AudioBackend_SetSaveMessage(SaveMessage_t Message)
{
    if (Message == SaveMessage) return;
    SaveMessage = Message;
    SendGameControl();
}

void AudioBackend_SetGameHeld(bool Held)
{
    if (Held && HoldSupport <= 0) return;
    if (Held != GameHeld) printf("GAME %s\n", Held ? "held (no game running)" : "running");
    GameHeld = Held;
    SendGameControl();
}

static void SetGameStopped(bool Stop)
{
    GameStopRequested = Stop;
}

static int GetRepeat(void) { return (int)MusicPlayer_GetRepeat(); }
static void SetRepeat(int Mode) { MusicPlayer_SetRepeat((MusicRepeat_t)Mode); }

static bool GetGameToHeadphones(void) { return GameToHeadphones; }

static bool GetMuteGame(void) { return MuteGameSetting; }

static void SetMuteGame(bool On)
{
    MuteGameSetting = On;
    nvs_handle_t Handle;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &Handle) == ESP_OK)
    {
        (void)nvs_set_u8(Handle, kNvsKeyMuteGame, On ? 1 : 0);
        (void)nvs_commit(Handle);
        nvs_close(Handle);
    }
}

static void SaveU8(const char *pKey, uint8_t Value)
{
    nvs_handle_t Handle;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &Handle) == ESP_OK)
    {
        (void)nvs_set_u8(Handle, pKey, Value);
        (void)nvs_commit(Handle);
        nvs_close(Handle);
    }
}

// SOUND screen: the settings live in sound_fx.c, saved here.
// Saved: 0 off, 1 music + game (what "on" was), 2 music only.
static int GetSoundCheck(void) { return (int)SoundFx_GetSoundCheckMode(); }
static void SetSoundCheck(int Mode)
{
    SoundFx_SetSoundCheckMode((SoundCheckMode_t)Mode);
    SaveU8(kNvsKeySoundCheck, (uint8_t)SoundFx_GetSoundCheckMode());
}
static const char *SoundCheckName(int Mode)
{
    return Mode >= 0 && Mode < kSoundCheck_Count ? SoundFx_SoundCheckName((SoundCheckMode_t)Mode) : NULL;
}
static int GetEq(void) { return (int)SoundFx_GetEq(); }
static void SetEq(int Eq) { SoundFx_SetEq((SoundEq_t)Eq); SaveU8(kNvsKeyEq, (uint8_t)SoundFx_GetEq()); }
static const char *EqName(int Eq) { return Eq >= 0 && Eq < kEq_Count ? SoundFx_EqName((SoundEq_t)Eq) : NULL; }
static void SetMono(bool On) { SoundFx_SetMono(On); SaveU8(kNvsKeyMono, On ? 1 : 0); }
static bool GetAutoPause(void) { return AutoPause; }
static void SetAutoPause(bool On)
{
    AutoPause = On;
    SaveU8(kNvsKeyAutoPause, On ? 1 : 0);
    printf("AUDIO auto-pause %s\n", On ? "on" : "off");
}
static void SetSpeed(uint16_t PerMille)
{
    SoundFx_SetSpeed(PerMille);
    nvs_handle_t Handle;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &Handle) == ESP_OK)
    {
        (void)nvs_set_u16(Handle, kNvsKeySpeed, SoundFx_GetSpeed());
        (void)nvs_commit(Handle);
        nvs_close(Handle);
    }
}

static void SetGameToHeadphones(bool On)
{
    GameToHeadphones = On;
    nvs_handle_t Handle;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &Handle) == ESP_OK)
    {
        (void)nvs_set_u8(Handle, kNvsKeyGameToHeadphones, On ? 1 : 0);
        (void)nvs_commit(Handle);
        nvs_close(Handle);
    }
}

void AudioBackend_OnFpgaVersion(uint8_t Major, uint8_t Minor)
{
    FpgaAudio_SetFpgaVersion(Major, Minor);
    HoldSupport = (Major > 18 || (Major == 18 && Minor >= 40)) ? 1 : 0;
    GbModeSupport = Major > 18 || (Major == 18 && Minor >= 41);
    GameCutSupport = Major > 18 || (Major == 18 && Minor >= 42);
    SaveMessageSupport = Major > 18 || (Major == 18 && Minor >= 48);
    LoudSpeaker = Major > 18 || (Major == 18 && Minor >= 50);
    // Right away (not at the next routing check): with the boot menu off this
    // lets the game start as early as possible.
    SendGameControl();
}

void AudioBackend_SetGameSilenced(bool Silenced)
{
    GameSilenced = Silenced;
    SendGameControl();
}

void AudioBackend_SetBootHeld(bool Held)
{
    GameHeld = Held;
}

static uint32_t FreeHeap(void)    { return (uint32_t)heap_caps_get_free_size(MALLOC_CAP_8BIT); }
static uint32_t MinFreeHeap(void) { return (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT); }
static uint32_t LargestBlock(void) { return (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT); }

// Menu level: music relative to the game (the wheel is the master volume).
static void SetVolume(uint8_t Volume)
{
    AudioOut_SetVolume(Volume);
}

// Called by the Bluetooth stack for every block of audio it sends.
static void PullPcm(int16_t *pSamples, size_t Bytes)
{
    AudioOut_SetSoftwareVolume(!BtAudio_HeadphoneVolumeActive());
    AudioOut_Read(pSamples, Bytes);
}

void AudioBackend_OnVolumeWheel(uint8_t Percent)
{
    // The wheel is the master volume: the codec follows it by itself (speaker
    // and headphone jack); here it sets the Bluetooth headphones' volume.
    // It is read continuously and jitters by a step now and then, so only
    // real movement counts after the first reading.
    static int Baseline = -1;
    if (Percent > 100) Percent = 100;
    if (Baseline >= 0 && Percent > Baseline - 3 && Percent < Baseline + 3) return;
    Baseline = Percent;
    const uint8_t Level = (uint8_t)((Percent * kAudioOut_MaxVolume + 50) / 100);
    if (AudioOut_IsVerbose()) printf("AUDIO volume wheel %u%% -> level %u\n", (unsigned)Percent, (unsigned)Level);
    AudioOut_SetMasterLevel(Level);
    BtAudio_SetHeadphoneVolume(Level);
}

void AudioBackend_OnHeadphoneJack(bool In)
{
    static int64_t InSince;
    const bool Was = AudioOut_HeadphoneJack();
    AudioOut_SetHeadphoneJack(In);
    if (In == Was) return;
    const int64_t Now = esp_timer_get_time();
    if (In) { InSince = Now; return; }
    // Pulled out while the music plays there (not over Bluetooth). A contact
    // that bounces while the plug goes in doesn't count.
    MusicStatus_t M;
    MusicPlayer_GetStatus(&M);
    printf("AUDIO jack out: auto-pause %s, music state %d, sink %d\n", AutoPause ? "on" : "off", (int)M.State,
           (int)AudioOut_GetSink());
    if (!AutoPause || AudioOut_GetSink() != kAudioSink_Fpga || Now - InSince < 500 * 1000) return;
    if (M.State != kMusic_Playing || MusicPlayer_IsAlarmAlone()) return;
    printf("AUDIO headphones pulled out: music paused\n");
    MusicPlayer_Pause();
}
static uint8_t GetVolume(void)        { return AudioOut_GetVolume(); }

// Music player, before it allocates its buffers (player task): with MUTE GAME
// on and game sound going to the headphones, park the game sound and wait
// for the routing timer to stop it and free its buffer.
static void MakeRoomForMusic(void)
{
    if (!MuteGameSetting || !FpgaAudio_RxRunning()) return;
    GameParkedAt = esp_timer_get_time();
    GameParked = true;
    printf("AUDIO game sound off while music starts (MUTE GAME is on)\n");
    // Wait until the buffer is really freed: the routing timer runs at low
    // priority, and the decoder should get that IRAM (else ~23 KB of normal
    // RAM goes to it, which Bluetooth then misses).
    for (int k = 0; k < 60 && (FpgaAudio_RxRunning() || AudioOut_GameBufferHeld()); ++k)
        vTaskDelay(pdMS_TO_TICKS(50));
    printf("AUDIO game buffer %s\n", AudioOut_GameBufferHeld() ? "still held" : "freed");
}

esp_err_t AudioBackend_Init(void)
{
    esp_err_t Err;
    if ((Err = AudioOut_Init()) != ESP_OK) goto Fail;
    // There is no separate music level any more: the wheel is the one volume
    // control, so music always plays at full level.
    if (AudioOut_GetVolume() != kAudioOut_MaxVolume) AudioOut_SetVolume(kAudioOut_MaxVolume);
    if ((Err = MusicPlayer_Init(OutputReady)) != ESP_OK) goto Fail;
    MusicPlayer_SetMemoryHook(MakeRoomForMusic);
    if ((Err = BtAudio_Init(PullPcm, BtDemand, OnRemoteCommand)) != ESP_OK) goto Fail;
    {
        nvs_handle_t Handle;
        if (nvs_open(kNvsNamespace, NVS_READONLY, &Handle) == ESP_OK)
        {
            uint8_t v;
            if (nvs_get_u8(Handle, kNvsKeyGameToHeadphones, &v) == ESP_OK) GameToHeadphones = v != 0;
            if (nvs_get_u8(Handle, kNvsKeyMuteGame, &v) == ESP_OK) MuteGameSetting = v != 0;
            if (nvs_get_u8(Handle, kNvsKeySoundCheck, &v) == ESP_OK) SoundFx_SetSoundCheckMode((SoundCheckMode_t)v);
            if (nvs_get_u8(Handle, kNvsKeyEq, &v) == ESP_OK) SoundFx_SetEq((SoundEq_t)v);
            if (nvs_get_u8(Handle, kNvsKeyMono, &v) == ESP_OK) SoundFx_SetMono(v != 0);
            if (nvs_get_u8(Handle, kNvsKeyAutoPause, &v) == ESP_OK) AutoPause = v != 0;
            uint16_t Speed;
            if (nvs_get_u16(Handle, kNvsKeySpeed, &Speed) == ESP_OK) SoundFx_SetSpeed(Speed);
            else if (nvs_get_u8(Handle, kNvsKeyOldSpeed, &v) == ESP_OK) SoundFx_SetSpeed((uint16_t)(v * 10u));
            if (nvs_get_u8(Handle, kNvsKeyGameCut, &v) == ESP_OK && v <= kGameCtl_CutMax) GameCutSetting = v;
            nvs_close(Handle);
        }
    }
    RouteTimer = xTimerCreate("audio_route", pdMS_TO_TICKS(kRoute_ms), pdTRUE, NULL, Route);
    if (RouteTimer == NULL || xTimerStart(RouteTimer, 0) != pdPASS) { Err = ESP_ERR_NO_MEM; goto Fail; }

    static const AudioUIBackend_t Backend = {
        .GetBtStatus = GetBtStatus,
        .GetFoundName = BtAudio_GetFoundName,
        .SetBtEnabled = SetBtEnabled,
        .StartScan = BtAudio_StartScan,
        .PairFound = BtAudio_PairFound,
        .ConnectSaved = BtAudio_ConnectSaved,
        .Disconnect = Disconnect,
        .ForgetSaved = ForgetSaved,
        .GetSavedName = BtAudio_GetSavedName,
        .ConnectSavedAt = BtAudio_ConnectSavedAt,
        .ForgetSavedAt = ForgetSavedAt,

        .GetMusicStatus = GetMusicStatus,
        .OpenLibrary = MusicPlayer_OpenCatalog,
        .NameAt = MusicPlayer_NameAt,
        .TitleAt = MusicPlayer_TitleAt,
        .IsDirectory = MusicPlayer_IsDirectory,
        .Enter = MusicPlayer_Enter,
        .Parent = MusicPlayer_Parent,
        .AtRoot = MusicPlayer_AtRoot,
        .CloseLibrary = MusicPlayer_CloseCatalog,
        .PlayIndex = PlayIndex,
        .TogglePause = MusicPlayer_TogglePause,
        .Next = MusicPlayer_Next,
        .Previous = MusicPlayer_Previous,
        .Stop = MusicPlayer_Stop,
        .Seek = MusicPlayer_Seek,
        .GetSoundCheck = GetSoundCheck,
        .SetSoundCheck = SetSoundCheck,
        .SoundCheckName = SoundCheckName,
        .GetEq = GetEq,
        .SetEq = SetEq,
        .EqName = EqName,
        .GetMono = SoundFx_GetMono,
        .SetMono = SetMono,
        .GetSpeed = SoundFx_GetSpeed,
        .SetSpeed = SetSpeed,
        .CatalogDir = MusicPlayer_CatalogDir,
        .GetShuffle = MusicPlayer_GetShuffle,
        .SetShuffle = MusicPlayer_SetShuffle,
        .SetQueueShuffle = MusicPlayer_SetQueueShuffle,
        .GetRepeat = GetRepeat,
        .SetRepeat = SetRepeat,
        .GetAutoPause = GetAutoPause,
        .SetAutoPause = SetAutoPause,
        .GetOutput = GetOutput,

        .RefreshPlaylists = Playlists_Refresh,
        .PlaylistName = Playlists_NameAt,
        .PlaylistSongCount = Playlists_SongCountAt,
        .ReleasePlaylists = Playlists_Release,
        .CreatePlaylist = Playlists_Create,
        .DeletePlaylist = Playlists_Delete,
        .RenamePlaylist = Playlists_Rename,
        .AddToPlaylist = Playlists_Add,
        .OpenPlaylist = OpenPlaylist,
        .PlaylistSongAt = Playlists_SongAt,
        .PlaylistSongTitle = PlaylistSongTitle,
        .ReleaseSongTitles = ReleaseSongTitles,
        .RemoveFromPlaylist = RemoveFromPlaylist,
        .ClosePlaylist = ClosePlaylist,
        .PlayPlaylist = PlayPlaylist,
        .ShuffleFolder = ShuffleFolder,

        .BrowseOpen = BrowseOpen,
        .BrowseState = BrowseState,
        .BrowseCount = Library_Count,
        .BrowseRow = Library_Row,
        .BrowseArtist = Library_Artist,
        .BrowseIsSongs = Library_IsSongList,
        .BrowseEnter = Library_Enter,
        .BrowseBack = Library_Back,
        .BrowseJump = Library_Jump,
        .BrowsePlay = BrowsePlay,
        .BrowseSongPath = Library_SongPathAtRow,
        .BrowseCanSwapName = Library_CanSwapName,
        .BrowseSwapName = Library_SwapName,
        .BrowseRelease = Library_Release,

        .QuizStart = SongQuiz_Start,
        .QuizUpdate = SongQuiz_Update,
        .QuizAnswer = SongQuiz_Answer,
        .QuizNext = SongQuiz_Next,
        .QuizPause = SongQuiz_Pause,
        .QuizStop = SongQuiz_Stop,
        .QuizBest = SongQuiz_GetBest,
        .QuizEraseBest = SongQuiz_EraseBest,
        .SetAlarm = MusicPlayer_SetAlarm,
        .KeepAlarm = MusicPlayer_KeepAlarm,

        .MaxPlaylistName = kPlaylists_MaxName,

        .ReopenMenu = ReopenMenu,

        .GetLibraryErrno = MusicPlayer_LastErrno,
        .GetFreeHeap = FreeHeap,
        .GetMinFreeHeap = MinFreeHeap,
        .GetLargestFreeBlock = LargestBlock,

        .GetGameToHeadphones = GetGameToHeadphones,
        .SetGameToHeadphones = SetGameToHeadphones,
        .IsSpeakerLinkAvailable = FpgaAudio_IsAvailable,
        .GetMuteGame = GetMuteGame,
        .SetGameStopped = SetGameStopped,
        .SetMuteGame = SetMuteGame,

        .GetAggressive = BtAudio_GetAggressive,
        .SetAggressive = BtAudio_SetAggressive,

        .GetVolume = GetVolume,
        .SetVolume = SetVolume,
        .MaxVolume = kAudioOut_MaxVolume,
    };
    SongQuiz_Init(PrepareOutput);
    AudioUI_RegisterBackend(&Backend);
    return ESP_OK;

Fail:
    ESP_LOGE(TAG, "audio init failed: %s", esp_err_to_name(Err));
    return Err;
}

// Console: "audio status" / "audio linktest"
static int AudioCommand(int argc, char **argv)
{
    const char *pVerb = argc > 1 ? argv[1] : "status";
    if (strcmp(pVerb, "linktest") == 0)
    {
        MusicPlayer_Stop();
        if (RouteTimer != NULL) xTimerStop(RouteTimer, portMAX_DELAY);
        FpgaAudio_StopRx();
        AudioOut_StopGame();
        const int Result = FpgaAudio_RunLinkTest();
        if (RouteTimer != NULL) xTimerStart(RouteTimer, portMAX_DELAY);
        return Result;
    }
    if (strcmp(pVerb, "headroom") == 0)
    {
        if (argc > 2) AudioOut_SetSpeakerHeadroom((uint8_t)atoi(argv[2]));
        printf("speaker music lowered by %u dB (saved)\n", AudioOut_GetSpeakerHeadroom());
        return 0;
    }
    if (strcmp(pVerb, "gamecut") == 0)
    {
        // Game sound on the speaker/wired with SOUND CHECK: 0, 6, 12 or 18 dB lower.
        if (argc > 2)
        {
            const int Db = atoi(argv[2]);
            GameCutSetting = (uint8_t)(Db <= 0 ? 0 : Db >= 18 ? 3 : (Db + 3) / 6);
            SaveU8(kNvsKeyGameCut, GameCutSetting);
        }
        printf("game sound on the speaker with sound check: %u dB lower (saved; one step less with FPGA 18.50+)%s\n", GameCutSetting * 6u,
               GameCutSupport ? "" : " - needs FPGA 18.42");
        return 0;
    }
    if (strcmp(pVerb, "cpu") == 0)
    {
#if configUSE_TRACE_FACILITY && configGENERATE_RUN_TIME_STATS
        // Who used the processors over 3 seconds (100% = one core).
        const UBaseType_t Max = uxTaskGetNumberOfTasks() + 4;
        TaskStatus_t *pA = calloc(Max, sizeof(TaskStatus_t)), *pB = calloc(Max, sizeof(TaskStatus_t));
        if (pA == NULL || pB == NULL) { free(pA); free(pB); printf("CPU: no memory\n"); return 1; }
        configRUN_TIME_COUNTER_TYPE TotalA = 0, TotalB = 0;
        const UBaseType_t nA = uxTaskGetSystemState(pA, Max, &TotalA);
        vTaskDelay(pdMS_TO_TICKS(3000));
        const UBaseType_t nB = uxTaskGetSystemState(pB, Max, &TotalB);
        const uint64_t Span = (uint64_t)(configRUN_TIME_COUNTER_TYPE)(TotalB - TotalA);
        printf("CPU over 3 s (%% of one core):\n");
        for (UBaseType_t b = 0; b < nB && Span > 0; ++b)
        {
            configRUN_TIME_COUNTER_TYPE Before = 0;
            for (UBaseType_t a = 0; a < nA; ++a)
                if (pA[a].xHandle == pB[b].xHandle) Before = pA[a].ulRunTimeCounter;
            const uint64_t Used = (uint64_t)(configRUN_TIME_COUNTER_TYPE)(pB[b].ulRunTimeCounter - Before);
            const unsigned Tenths = (unsigned)(Used * 1000u / Span);
            if (Tenths == 0) continue;
            const BaseType_t Core = xTaskGetCoreID(pB[b].xHandle);
            printf("  %-16s %3u.%u%%  prio %2u  core %s\n", pB[b].pcTaskName, Tenths / 10, Tenths % 10,
                   (unsigned)pB[b].uxCurrentPriority, Core == tskNO_AFFINITY ? "any" : Core == 0 ? "0" : "1");
        }
        free(pA);
        free(pB);
        return 0;
#else
        printf("CPU: needs CONFIG_FREERTOS_USE_TRACE_FACILITY and CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS\n");
        return 1;
#endif
    }
    if (strcmp(pVerb, "mem") == 0)
    {
        // Memory now and at its lowest since power-on (DRAM: normal RAM;
        // IRAM: the fast RAM the audio buffers prefer).
        printf("MEM dram free=%u largest=%u lowest=%u | iram free=%u largest=%u\n",
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
               (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT),
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_EXEC | MALLOC_CAP_32BIT),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_EXEC | MALLOC_CAP_32BIT));
        AudioBackend_PrintDiag("MEM audio");
        return 0;
    }
    if (strcmp(pVerb, "status") != 0)
    {
        printf("usage: audio status|mem|cpu|linktest|headroom [dB]|gamecut [0|6|12|18]\n");
        return 1;
    }
    static const char *const Sinks[] = { "none", "bluetooth", "speaker" };
    printf("{\"link\":%s,\"output\":\"%s\",\"speaker_tx\":%s,\"game_rx\":%s,\"speaker_muted\":%s,"
           "\"game_sound\":\"%s\",\"mute_game\":%s,\"game_muted_now\":%s,\"game_control\":%u,\"music_vol\":%u}\n",
           FpgaAudio_IsAvailable() ? "true" : "false", Sinks[AudioOut_GetSink()],
           FpgaAudio_TxRunning() ? "true" : "false", FpgaAudio_RxRunning() ? "true" : "false",
           SpeakerMuted ? "true" : "false", GameToHeadphones ? "headphones" : "speaker",
           MuteGameSetting ? "true" : "false", GameMutedForMusic ? "true" : "false", (unsigned)SentGameControl,
           (unsigned)AudioOut_GetVolume());
    return 0;
}

esp_err_t AudioBackend_RegisterConsoleCommands(void)
{
    esp_err_t Err = BtAudio_RegisterConsoleCommand();
    if (Err == ESP_OK) Err = MusicPlayer_RegisterConsoleCommand();
    if (Err == ESP_OK) Err = Playlists_RegisterConsoleCommand();
    if (Err == ESP_OK) Err = Library_RegisterConsoleCommand();
    if (Err == ESP_OK)
    {
        const esp_console_cmd_t Command = {
            .command = "audio",
            .help = "Audio routing: status, mem (memory use), cpu (who uses the processors), linktest (checks the FPGA audio link), headroom [dB] (lowers speaker music)",
            .hint = NULL,
            .func = AudioCommand,
        };
        Err = esp_console_cmd_register(&Command);
    }
    return Err;
}
