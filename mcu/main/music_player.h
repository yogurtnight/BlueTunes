#pragma once

// MP3 player. Music lives in the MUSIC folder at the top of the SD card
// (subfolders allowed). Playing a file queues every MP3 in that folder, in
// the folder's order, starting from the chosen one: albums as tagged (album,
// disc, track number), untagged songs after them by name. Playlists
// (playlists.h) queue their own list. SHUFFLE plays the queue in a random
// order. Titles, artists and albums come from the ID3 tags, in UTF-8.
//
// Decoded audio goes to audio_out (Bluetooth headphones or the speaker link).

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
    char Title[96];         // current song: tag title, else file name without extension (UTF-8)
    char Artist[64];        // from the tags ("" if none)
    char Album[64];
    uint16_t Track;         // 1-based position in the folder
    uint16_t TrackCount;
    uint32_t Elapsed_s;
    uint32_t Duration_s;    // song length (estimated for VBR files without a header); 0: unknown
    char Message[32];       // last notable event, for the UI
    char Source[32];        // folder or playlist being played
    bool Shuffle;
    bool Waiting;           // paused only until the headphones connect
    // Clips (MusicPlayer_PlayClip): the last one heard, the last one that ended
    // by itself or was stopped, and whether that was because of its file.
    uint32_t HeardClip, EndedClip;
    bool BadClip;
    uint32_t Generation;    // increments on every change
} MusicStatus_t;

// Returns true when there is somewhere to send audio right now.
typedef bool (*MusicOutputReadyFn_t)(void);

esp_err_t MusicPlayer_Init(MusicOutputReadyFn_t OutputReady);

// Called on the player task just before it allocates its decoder buffers, so
// the audio backend can free memory it can do without while music plays.
typedef void (*MusicMemoryHook_t)(void);
void MusicPlayer_SetMemoryHook(MusicMemoryHook_t Hook);

// Folder browsing for the menu. NameAt returns the raw file/folder name;
// TitleAt a song's tag title, or an album folder's album name (its songs'
// album tag, when they agree), in UTF-8; NULL if none.
esp_err_t MusicPlayer_OpenCatalog(size_t *pCount);
const char *MusicPlayer_NameAt(size_t Index);
const char *MusicPlayer_TitleAt(size_t Index);
bool MusicPlayer_IsDirectory(size_t Index);
esp_err_t MusicPlayer_Enter(size_t Index, size_t *pCount);
esp_err_t MusicPlayer_Parent(size_t *pCount, size_t *pSelected);
bool MusicPlayer_AtRoot(void);
int MusicPlayer_LastErrno(void);    // errno from the last failed folder read, for diagnostics
void MusicPlayer_CloseCatalog(void);

// The folder the catalog is showing (full path, e.g. "/sdcard/MUSIC/Rock").
const char *MusicPlayer_CatalogDir(void);

// Starts playing catalog entry Index (must be a file) and the rest of its folder.
esp_err_t MusicPlayer_PlayIndex(size_t Index);

// Plays a list of files: each is pPrefix + "/" + entry (entries may contain
// folders, e.g. prefix "/sdcard", entry "MUSIC/Rock/song.mp3"). Takes
// ownership of ppEntries and its strings (malloc'd), also on failure.
// Start is the entry to begin with; MUSIC_START_ANY means the first one, or a
// random one with shuffle on. pSource names the list for the UI. Shuffle:
// random order for this list, whatever the shuffle setting is.
#define MUSIC_START_ANY ((size_t)-1)
esp_err_t MusicPlayer_PlayList(const char *pPrefix, char **ppEntries, size_t Count, size_t Start,
                               const char *pSource, bool Shuffle);

// Plays songs from the library index, from song Start (or MUSIC_START_ANY, as
// above), without holding them in RAM.
struct LibraryQueue;
esp_err_t MusicPlayer_PlayLibrary(const struct LibraryQueue *pQueue, size_t Start, const char *pSource, bool Shuffle);

// Plays one song of the index from the middle, over and over until stopped or
// followed by something else: PerMille of the way in, or a bit further if
// it's quiet there. Its name isn't in the status, and next, previous and
// skimming do nothing. *pClip: its number (see MusicStatus_t).
esp_err_t MusicPlayer_PlayClip(const struct LibraryQueue *pQueue, unsigned PerMille, uint32_t *pClip);

// Skims through the playing song: Seconds forward (or back, negative). Past
// the end goes to the next song. Works while paused too.
void MusicPlayer_Seek(int Seconds);

// Every MP3 in folder pDir (full path) and the folders in it, in random order.
// NULL: the whole MUSIC folder (SHUFFLE ALL). The shuffle setting stays as it
// is. *pSongs: how many were found. ESP_ERR_NOT_FOUND: none.
esp_err_t MusicPlayer_ShuffleFolder(const char *pDir, size_t *pSongs);

// Shuffle: random order, remembered across restarts. Turning it on while a
// song plays keeps that song and shuffles the rest. Songs started with a
// shuffle of their own (above) aren't affected by the setting; NOW PLAYING
// switches theirs with SetQueueShuffle (else that changes the setting).
void MusicPlayer_SetShuffle(bool On);
void MusicPlayer_SetQueueShuffle(bool On);
bool MusicPlayer_GetShuffle(void);

// Repeat, remembered across restarts: what's playing from the top again after
// its last song (the album, playlist, folder or group), or the same song over
// and over (Next still goes on to the next one).
typedef enum { kRepeat_Off, kRepeat_All, kRepeat_One, kNumRepeats } MusicRepeat_t;
MusicRepeat_t MusicPlayer_GetRepeat(void);
void MusicPlayer_SetRepeat(MusicRepeat_t Mode);

void MusicPlayer_TogglePause(void);
void MusicPlayer_Pause(void);
void MusicPlayer_Resume(void);
void MusicPlayer_Next(void);
void MusicPlayer_Previous(void);
void MusicPlayer_Stop(void);

void MusicPlayer_GetStatus(MusicStatus_t *pStatus);

// The timer's beeps. Music that plays is paused for them, and stays paused.
// KeepAlarm: call about once a second while they should go on; false: ended.
void MusicPlayer_SetAlarm(bool On);
bool MusicPlayer_KeepAlarm(void);
bool MusicPlayer_IsAlarmOn(void);
// The beeps are all that plays (a pause would end them, not pause a song).
bool MusicPlayer_IsAlarmAlone(void);

// Shows a message in the music status line (e.g. why a song didn't start).
void MusicPlayer_SetMessage(const char *pMessage);

esp_err_t MusicPlayer_RegisterConsoleCommand(void);
