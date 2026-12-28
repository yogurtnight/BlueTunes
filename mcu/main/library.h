#pragma once

// The music library by artist, album, song, genre and year.
//
// Every MP3's tags are read once and kept, sorted, in an index file on the SD
// card (MUSIC/.library1.bin): RAM is short, so nothing the size of the library
// is ever held in it. Opening a list for the first time after a start checks
// whether songs were added, changed or removed (names, sizes and dates only,
// which is quick) and brings the index up to date in the background.
//
// The menu walks through it like this: a view's groups (artists, say), then
// the group's albums with "All Songs" first, then songs. A queue for the
// player is a stretch of one of the sorted lists (LibraryQueue_t).

#include "esp_err.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    kLibView_Artists,
    kLibView_Albums,
    kLibView_Songs,
    kLibView_Genres,
    kLibView_Years,
    kNumLibViews,
} LibraryView_t;

typedef enum {
    kLibrary_Checking,      // looking for changes
    kLibrary_Reading,       // tags: Done of Total songs
    kLibrary_Sorting,       // Done of Total lists
    kLibrary_Ready,
    kLibrary_Empty,         // no songs
    kLibrary_Failed,
} LibraryState_t;

// Songs in one of the index's sorted lists.
typedef struct LibraryQueue {
    int8_t Slot;            // which index file (it is kept while a queue uses it)
    uint32_t Order;         // where the song numbers start in the file
    uint32_t Count;
} LibraryQueue_t;

// --- The menu ---------------------------------------------------------------
// Starts at the top of a view. The lists can be read once the state is Ready.
void Library_Open(LibraryView_t View);
LibraryState_t Library_GetState(uint32_t *pDone, uint32_t *pTotal, esp_err_t *pError);
size_t Library_Count(void);
// Row's text, in the menu's language where it isn't a name. *pSongs: how many
// songs are in it, 0 for a song. false: the card could not be read.
bool Library_Row(size_t Index, char *pName, size_t NameSize, uint32_t *pSongs);
// The artist of an album row (or "").
void Library_Artist(size_t Index, char *pName, size_t NameSize);
bool Library_IsSongList(void);
esp_err_t Library_Enter(size_t Index);
bool Library_Back(size_t *pSelected);           // false: at the top already
// The row where the next (or this / the previous) first letter starts. Lists
// that aren't alphabetical: a few rows on.
size_t Library_Jump(size_t Index, bool Forward);
// The songs to play for a row: a song's whole list (*pStart: its place in it),
// a group's songs. pSource names them.
esp_err_t Library_GetQueue(size_t Index, LibraryQueue_t *pQueue, size_t *pStart, char *pSource, size_t SourceSize);
esp_err_t Library_SongPathAtRow(size_t Index, char *pPath, size_t PathSize);
// Artists by last name or not. In the list of artists: the other way for the
// one in this row, from the next Library_Open on (kept in MUSIC/artists.txt).
// pSort: how it is sorted then. ESP_ERR_NOT_SUPPORTED: only one way to do it.
bool Library_CanSwapName(void);
esp_err_t Library_SwapName(size_t Index, char *pSort, size_t SortSize);
// Frees the RAM and closes the file; the place in the lists is kept.
void Library_Release(void);

// Songs may have changed (the computer had the card): check before the next use.
void Library_Invalidate(void);

// --- The song quiz ----------------------------------------------------------
// Song Index of all songs, by title, whatever the menu shows. TitleId is the
// same for titles that sound the same: "Yesterday" and "Yesterday (Live)". 0:
// it has no title.
typedef struct LibrarySong {
    LibraryQueue_t Queue;   // just this song
    uint32_t TitleId;
    char Title[96];
    char Artist[64];
} LibrarySong_t;
size_t Library_NumSongs(void);
bool Library_SongAt(size_t Index, LibrarySong_t *pSong);

// --- The player -------------------------------------------------------------
// Full path of a queue's song. The card must be mounted.
bool Library_QueuePath(const LibraryQueue_t *pQueue, size_t Index, char *pPath, size_t PathSize);
void Library_SetQueueSlot(int Slot);            // -1: no queue uses an index

esp_err_t Library_RegisterConsoleCommand(void);
