#pragma once

// AUDIO menu tab: Bluetooth headphones, the MP3 player, playlists and MUSIC
// MODE (a full-screen player with its own buttons, screen off and a lock).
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
    char SavedName[kAudioUI_NameLength];    // the current device (most recently used)
    uint8_t NumSaved;                       // remembered devices, current first
    char Message[kAudioUI_NameLength];
    uint8_t NumFound;
    uint32_t Generation;
} AudioUIBtStatus_t;

typedef struct {
    AudioUIMusicState_t State;
    char Title[96];                         // UTF-8, like Artist and Album
    char Artist[64];
    char Album[64];
    uint16_t Track;
    uint16_t TrackCount;
    uint32_t Elapsed_s;
    uint32_t Duration_s;                    // 0: unknown
    char Message[kAudioUI_NameLength];
    char Source[kAudioUI_NameLength];       // folder or playlist playing
    bool Shuffle;                           // the order of what's playing (GetShuffle: the setting)
    uint32_t Generation;
} AudioUIMusicStatus_t;

typedef enum {
    kAudioUI_OutputNone,
    kAudioUI_OutputHeadphones,
    kAudioUI_OutputSpeaker,
} AudioUIOutput_t;

typedef enum {
    kAudioUI_BrowseArtists,
    kAudioUI_BrowseAlbums,
    kAudioUI_BrowseSongs,
    kAudioUI_BrowseGenres,
    kAudioUI_BrowseYears,
} AudioUIBrowse_t;

typedef enum {
    kAudioUI_BrowseChecking,        // looking for new songs
    kAudioUI_BrowseReading,         // their tags
    kAudioUI_BrowseSorting,
    kAudioUI_BrowseReady,
    kAudioUI_BrowseEmpty,
    kAudioUI_BrowseFailed,
} AudioUIBrowseState_t;

// SONG QUIZ (see song_quiz.h)
enum { kAudioUI_QuizChoices = 5 };
typedef enum {
    kAudioUI_QuizOff,
    kAudioUI_QuizLibrary,           // Library: what the index is doing (or why it isn't there)
    kAudioUI_QuizTooFew,            // songs with different titles
    kAudioUI_QuizStarting,          // the song isn't heard yet
    kAudioUI_QuizPlaying,
    kAudioUI_QuizAnswer,            // Right and Picked (-1: time's up)
    kAudioUI_QuizPaused,            // Message: why
    kAudioUI_QuizOver,
} AudioUIQuizState_t;

typedef struct {
    AudioUIQuizState_t State;
    AudioUIBrowseState_t Library;
    uint32_t Done, Total;
    esp_err_t Error;
    uint8_t Round, Rounds, Correct;
    uint16_t Score, Best;
    bool NewBest;
    char Titles[kAudioUI_QuizChoices][96];
    char Artist[64];                // with the answer
    int8_t Right, Picked;
    uint8_t Points;                 // for this answer
    uint16_t TimeLeft;              // 1000 to 0 (changes without a new Generation)
    char Message[32];
    uint32_t Generation;
} AudioUIQuiz_t;

// Start value for PlayPlaylist: from the top (or a random song with shuffle).
#define AUDIO_UI_START_ANY ((size_t)-1)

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
    bool (*GetSavedName)(uint8_t Index, char Name[kAudioUI_NameLength]);   // remembered devices
    void (*ConnectSavedAt)(uint8_t Index);  // switch to it (it becomes the current one)
    void (*ForgetSavedAt)(uint8_t Index);

    // Music library and playback
    void (*GetMusicStatus)(AudioUIMusicStatus_t *pStatus);
    esp_err_t (*OpenLibrary)(size_t *pCount);
    const char *(*NameAt)(size_t Index);
    const char *(*TitleAt)(size_t Index);   // a song's tag title (UTF-8), NULL: none
    bool (*IsDirectory)(size_t Index);
    esp_err_t (*Enter)(size_t Index, size_t *pCount);
    esp_err_t (*Parent)(size_t *pCount, size_t *pSelected);
    bool (*AtRoot)(void);
    void (*CloseLibrary)(void);
    esp_err_t (*PlayIndex)(size_t Index);
    void (*TogglePause)(void);
    void (*Next)(void);
    void (*Previous)(void);
    void (*Stop)(void);
    void (*Seek)(int Seconds);              // skim within the song (negative: back)
    const char *(*CatalogDir)(void);        // full path of the folder shown
    bool (*GetShuffle)(void);
    void (*SetShuffle)(bool On);            // the setting
    void (*SetQueueShuffle)(bool On);       // what's playing
    int (*GetRepeat)(void);                 // 0 off, 1 all of what's playing, 2 the song
    void (*SetRepeat)(int Mode);
    AudioUIOutput_t (*GetOutput)(void);

    // SOUND screen (music): sound check, equalizer presets, mono, speed.
    // NULL: not offered.
    int (*GetSoundCheck)(void);                 // a mode: 0 is off
    void (*SetSoundCheck)(int Mode);
    const char *(*SoundCheckName)(int Mode);    // NULL past the last mode
    int (*GetEq)(void);
    void (*SetEq)(int Eq);
    const char *(*EqName)(int Eq);          // NULL past the last preset
    bool (*GetMono)(void);
    void (*SetMono)(bool On);
    uint16_t (*GetSpeed)(void);             // 1000 = normal
    void (*SetSpeed)(uint16_t PerMille);    // 750..1500, steps of 25
    bool (*GetAutoPause)(void);             // pause when headphones are unplugged / disconnect
    void (*SetAutoPause)(bool On);

    // Playlists (see playlists.h; song paths are from the SD card's root)
    esp_err_t (*RefreshPlaylists)(size_t *pCount);
    const char *(*PlaylistName)(size_t Index);  // static buffer: copy it
    uint16_t (*PlaylistSongCount)(size_t Index);
    void (*ReleasePlaylists)(void);
    esp_err_t (*CreatePlaylist)(size_t *pIndex);
    esp_err_t (*DeletePlaylist)(size_t Index);
    esp_err_t (*RenamePlaylist)(size_t Index, const char *pName, size_t *pIndex);
    esp_err_t (*AddToPlaylist)(size_t Index, const char *pFullPath, bool Folder, size_t *pAdded);
    esp_err_t (*OpenPlaylist)(size_t Index, size_t *pCount);
    const char *(*PlaylistSongAt)(size_t Song);
    const char *(*PlaylistSongTitle)(size_t Song);  // tag title (UTF-8), NULL: none
    void (*ReleaseSongTitles)(void);        // frees them (read again when next asked)
    esp_err_t (*RemoveFromPlaylist)(size_t Song);
    void (*ClosePlaylist)(void);
    // The open one; AUDIO_UI_START_ANY: from the top. Shuffle: random order
    // this time, whatever the setting is.
    esp_err_t (*PlayPlaylist)(size_t Song, bool Shuffle);
    // Every song in a folder (full path) and the folders in it, random order.
    // NULL: all music (SHUFFLE ALL).
    esp_err_t (*ShuffleFolder)(const char *pDir, size_t *pSongs);

    // Music by artist, album, song, genre and year: groups of songs, maybe
    // their albums ("All Songs" first), then songs. BrowseOpen shows a view
    // from the top; its songs may have to be read first (BrowseState).
    void (*BrowseOpen)(AudioUIBrowse_t View);
    AudioUIBrowseState_t (*BrowseState)(uint32_t *pDone, uint32_t *pTotal, esp_err_t *pError);
    size_t (*BrowseCount)(void);
    bool (*BrowseRow)(size_t Index, char *pName, size_t NameSize, uint32_t *pSongs);
    void (*BrowseArtist)(size_t Index, char *pName, size_t NameSize);
    bool (*BrowseIsSongs)(void);
    esp_err_t (*BrowseEnter)(size_t Index);
    bool (*BrowseBack)(size_t *pSelected);
    size_t (*BrowseJump)(size_t Index, bool Forward);       // to another first letter
    esp_err_t (*BrowsePlay)(size_t Index, bool Shuffle, size_t *pSongs);
    esp_err_t (*BrowseSongPath)(size_t Index, char *pPath, size_t PathSize);
    // The list of artists: sorts the one in a row by first or last name from
    // the next BrowseOpen on. pSort: how. ESP_ERR_NOT_SUPPORTED: one way only.
    bool (*BrowseCanSwapName)(void);
    esp_err_t (*BrowseSwapName)(size_t Index, char *pSort, size_t SortSize);
    void (*BrowseRelease)(void);                            // frees RAM; the place is kept

    // SONG QUIZ. Update moves the game on: call it often while it's shown.
    // NULL: not offered.
    void (*QuizStart)(void);
    const AudioUIQuiz_t *(*QuizUpdate)(void);
    void (*QuizAnswer)(int Choice);
    void (*QuizNext)(void);         // after an answer, or a pause
    void (*QuizPause)(void);
    void (*QuizStop)(void);
    uint16_t (*QuizBest)(void);     // the saved one (0: none)
    void (*QuizEraseBest)(void);
    // The timer's beeps (see MusicPlayer_SetAlarm).
    void (*SetAlarm)(bool On);
    bool (*KeepAlarm)(void);

    uint8_t MaxPlaylistName;

    // Puts the menu back up (MUSIC MODE's lock keeps it open in a pocket)
    void (*ReopenMenu)(void);

    // Diagnostics
    int (*GetLibraryErrno)(void);
    uint32_t (*GetFreeHeap)(void);          // bytes free now
    uint32_t (*GetMinFreeHeap)(void);       // lowest since boot
    uint32_t (*GetLargestFreeBlock)(void);  // biggest single allocation possible

    // GAME SOUND: game audio to the headphones (speaker muted) or the speaker
    bool (*GetGameToHeadphones)(void);
    void (*SetGameToHeadphones)(bool On);
    bool (*IsSpeakerLinkAvailable)(void);   // FPGA with the audio link (18.39+)

    // MUTE GAME: no game sound while music plays (in the headphones)
    bool (*GetMuteGame)(void);
    void (*SetMuteGame)(bool On);
    // Pause the game (FPGA packet 0x11) while MUSIC MODE is open or locked
    void (*SetGameStopped)(bool Stop);

    // AGGRESSIVE: take the headphones whenever Bluetooth is on
    bool (*GetAggressive)(void);
    void (*SetAggressive)(bool On);

    // Volume
    uint8_t (*GetVolume)(void);
    void (*SetVolume)(uint8_t Volume);
    uint8_t MaxVolume;
} AudioUIBackend_t;

void AudioUI_RegisterBackend(const AudioUIBackend_t *pBackend);
const AudioUIBackend_t *AudioUI_GetBackend(void);       // NULL: none (for Song Quiz)

OSD_Result_t AudioUI_Draw(void *pArg);
OSD_Result_t AudioUI_OnButton(Button_t Button, ButtonState_t State, void *pArg);
OSD_Result_t AudioUI_OnTransition(void *pArg);
// Buttons the tab keeps from the menu (Left/Right in MUSIC MODE, while
// renaming and while locked); see MenuTab_t.fnClaimedButtons.
uint16_t AudioUI_ClaimedButtons(void);
// HOME's MUSIC MODE: show the full-screen player (the AUDIO tab must be the
// current tab).
void AudioUI_OpenMusicMode(void);
// MUSIC MODE's lock is on (it keeps the menu open by itself).
bool AudioUI_IsLocked(void);
