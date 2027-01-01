#pragma once

// The game library: every SD game with what is known about it.
//
// An index on the SD card (CHROMAGIC/.games1.bin) has the games in
// alphabetical order, each with its kind, maker, genre, year and players. It is brought
// up to date in the background when the SD games are opened for the first time
// after a start, or after the computer had the card: names, sizes and dates
// only, and the headers of new games. Then new games are read once as a whole
// for their CRC32, which is what the database knows them by; that waits while
// a game runs or loads. Lists are read from the index a few rows at a time.
//
// Paths are below BACKUPS ("Game Boy (Color)/Pokemon/Silver.gbc").

#include "esp_err.h"
#include "gb_mode.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    kGamesView_All,             // (the folders: rom_browser.c shows them itself)
    kGamesView_GameBoy,         // sold for the Game Boy, whatever else they can do
    kGamesView_Color,
    kGamesView_Dual,
    kGamesView_ColorOnly,
    kGamesView_Makers,          // from here on: groups
    kGamesView_Genres,
    kGamesView_Years,
    kGamesView_Players,
    kNumGamesViews,
} GamesView_t;

typedef enum {
    kGames_Checking,            // looking for new games: Done of Total
    kGames_Moving,              // into the console's folder: Done of Total
    kGames_Renaming,            // files, to their game's title: Done of Total
    kGames_Ready,
    kGames_Empty,
    kGames_Failed,
} GamesState_t;

typedef struct {
    char Title[96];             // "": not in the database
    char Developer[48], Publisher[48];
    char Release[64];           // "English (USA)  1.1"
    const char *pGenre;         // English, a text of the menu; or ""
    uint16_t Year;              // 0: not known
    uint8_t Month, Day;
    uint8_t Players;
    bool Chromatic;
    GbModeKind_t Kind;
    bool GameBoy;               // listed as a Game Boy game
    bool Pending;               // not read yet: ask again
} GameDetails_t;

void Games_Open(void);          // the list comes up
void Games_Close(void);
GamesState_t Games_GetState(uint32_t *pDone, uint32_t *pTotal, esp_err_t *pError);
void Games_Invalidate(void);    // games may have changed: check before the next use
// Reading new games: Done of Total. false: all are known.
bool Games_IsReading(uint32_t *pDone, uint32_t *pTotal);
uint32_t Games_Changes(void);   // goes up when more is known about a game
uint32_t Games_Listings(void);  // ...and when all titles are there, or the order is another

// --- Lists (once the state is Ready) ----------------------------------------
// A view's games or groups; with Group: the games in one.
enum { kGames_NoGroup = -1 };
esp_err_t Games_SetList(GamesView_t View, int Group, size_t *pCount);
// pName: what to show, without an extension. pKey: finds it again (Games_RowOf)
// after Games_SetList.
bool Games_At(size_t Index, char *pPath, size_t Size, char *pName, size_t NameSize, uint32_t *pKey);
size_t Games_RowOf(uint32_t Key, size_t Otherwise);
// All games, for the list by folders (GameTable_ShownName).
void Games_EachTitle(void (*OnTitle)(const char *pPath, uint16_t Title, uint16_t Release, bool Brackets, void *pArg), void *pArg);
bool Games_GroupAt(size_t Index, int *pGroup, uint32_t *pGames);
size_t Games_IndexOf(int Group);                // a group's row, or 0
// The row where the next (this, the previous) first letter starts.
size_t Games_Jump(size_t Index, bool Forward);

// --- One game ---------------------------------------------------------------
esp_err_t Games_Details(const char *pPath, GameDetails_t *pDetails);
// Lists it as a Game Boy game or as a Game Boy Color game. Kept on the card
// (CHROMAGIC/GAMETYPE.TXT); the way it starts doesn't change.
esp_err_t Games_SetGameBoy(const char *pPath, bool GameBoy);

// --- Moving -----------------------------------------------------------------
// Games lying loose in BACKUPS into its folder "Game Boy (Color)", with their
// saves. One whose name is taken there stays where it is.
bool Games_CanMove(void);                       // are there any?
void Games_Move(void);                          // in the background: kGames_Moving
void Games_MoveResult(uint32_t *pMoved, uint32_t *pLeft);     // or renamed

// --- Renaming ---------------------------------------------------------------
// Files of games that are exact copies, to the game's title, with their saves.
// How many have another name; pWhich changes when others are among them.
// false: not counted yet.
// Where the backup of a cartridge goes, with the card mounted: into the folder
// "Game Boy (Color)" (made if it isn't there). A backup of it that still lies
// loose in BACKUPS is replaced where it is, so there won't be two.
const char *Games_BackupFolder(const char *pStem, const char *pExtension);
// A game from the SD card runs (not a cartridge): its files must stay.
bool Games_SdGameRuns(void);
bool Games_CanRename(uint32_t *pGames, uint32_t *pWhich);
void Games_Rename(void);                        // in the background: kGames_Renaming
