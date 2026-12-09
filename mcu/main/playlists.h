#pragma once

// Playlists made on the Chromatic, saved on the SD card as standard .m3u8
// files in the PLAYLISTS folder, so they can also be opened or edited on a
// computer. Each line is a song's path relative to the playlist file, e.g.
// "../MUSIC/Rock/Song.mp3". Files made elsewhere (.m3u or .m3u8, with
// relative paths, paths from the card's root, or Windows paths like
// "E:\MUSIC\Song.mp3") are read too.
//
// Only the menu uses these (one task), so there is no locking.

#include "esp_err.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef PLAYLISTS_ROOT
#define PLAYLISTS_ROOT "/sdcard"
#endif
#define PLAYLISTS_DIR PLAYLISTS_ROOT "/PLAYLISTS"

enum {
    kPlaylists_Max = 32,
    kPlaylists_MaxSongs = 256,
    kPlaylists_MaxName = 20,        // characters in a name typed on the Chromatic
};

// --- The list of playlists -------------------------------------------------
// Reads the PLAYLISTS folder: names (file names without the extension, in
// name order) and how many songs each has.
esp_err_t Playlists_Refresh(size_t *pCount);
size_t Playlists_Count(void);
const char *Playlists_NameAt(size_t Index);
uint16_t Playlists_SongCountAt(size_t Index);
void Playlists_Release(void);       // frees the list (and the open playlist)

// Makes an empty playlist called "PLAYLIST <n>" (the first free number),
// refreshes the list and returns the new one's position in it.
esp_err_t Playlists_Create(size_t *pIndex);
esp_err_t Playlists_Delete(size_t Index);
// Renames playlist Index; the list is refreshed and *pIndex is its new position.
// ESP_ERR_INVALID_STATE: a playlist with that name already exists.
esp_err_t Playlists_Rename(size_t Index, const char *pNewName, size_t *pIndex);

// Adds one MP3 (Folder false) or every MP3 directly inside a folder (Folder
// true) to playlist Index. pFullPath is e.g. "/sdcard/MUSIC/Rock/Song.mp3".
// Songs already in the playlist are skipped. *pAdded: how many were added.
// ESP_ERR_NO_MEM also means the playlist is full (kPlaylists_MaxSongs).
esp_err_t Playlists_Add(size_t Index, const char *pFullPath, bool Folder, size_t *pAdded);

// --- One playlist's songs ----------------------------------------------------
esp_err_t Playlists_Open(size_t Index, size_t *pCount);
bool Playlists_IsOpen(void);
size_t Playlists_OpenIndex(void);
size_t Playlists_SongCount(void);
const char *Playlists_SongAt(size_t Song);      // path from the card's root
esp_err_t Playlists_RemoveSong(size_t Song);    // and saves the file
void Playlists_Close(void);

// A copy of the open playlist's songs for MusicPlayer_PlayList (prefix
// PLAYLISTS_ROOT). The caller owns the copy.
esp_err_t Playlists_CopySongs(char ***pppSongs, size_t *pCount);

// Turns one line of a playlist file into a path from the card's root
// ("MUSIC/Rock/Song.mp3"). False for comments, blank lines, non-MP3 files and
// paths that leave the card. Exposed for tests.
bool Playlists_NormalizeLine(const char *pLine, char *pOut, size_t OutSize);

esp_err_t Playlists_RegisterConsoleCommand(void);
