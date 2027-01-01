#pragma once

// The games BlueTunes knows (game_table.inc, made by tools/make_game_table.py
// from libretro-database and tools/games/games.txt). Plain C, tested on a PC.

#include "gb_mode.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {                          // GameInfo_t.Notes
    kGameNote_GameBoy = 1,      // sold as a Game Boy game although it has color
    kGameNote_Dual = 2,         // runs on a Game Boy whatever its header says
    kGameNote_Chromatic = 4,
    kGameNote_Exact = 8,        // known by its contents, not only by a name
};

typedef struct {                // 0: not known
    uint16_t Release;           // language, region, version: exact copies only
    uint16_t Title;
    uint16_t Developer, Publisher;      // numbers in alphabetical order
    uint8_t Year;               // since 1970
    uint8_t Genre;
    uint8_t Players;
    uint8_t Notes;
    uint8_t Month, Day;         // of the release, for some of our own
} GameInfo_t;

// Everything known about a game. pTitle16: the 16 bytes at 0x134 of its
// header. pFileName: without folders. pCrc: of the whole file, or NULL. A file
// that isn't an exact copy of a game is known by its name.
void GameTable_Find(const char *pTitle16, const char *pFileName, const uint32_t *pCrc, GameInfo_t *pInfo);

// As GbMode_Kind, but right for games whose header is wrong.
GbModeKind_t GameTable_Kind(const uint8_t *pHeader, size_t Size, const char *pFileName);

// "English (USA, Europe)  1.1", or "".
void GameTable_Release(uint16_t Release, char *pOut, size_t Size);
// What a list shows: the title, or the file's name if there is none. With what
// the file's name has in brackets, if asked for. A game that came out in several
// versions has its version behind it: "(1.1)". If a game next to it has the
// same title (Twin): with its version and region.
void GameTable_ShownName(uint16_t Title, uint16_t Release, bool Brackets, bool Twin, const char *pFileName, char *pOut, size_t Size);
// A good file name for a game with this title: "Name - Part 1.gb", with its
// version if there are several: "Name - Part 1 (1.1).gb", or for a
// Twin "Name - Part 1 (1.1, USA).gb", with pFileName's extension. Only plain
// letters. false: there is none.
bool GameTable_FileName(uint16_t Title, uint16_t Release, bool Twin, const char *pFileName, char *pOut, size_t Size);
// For sorting as shown (memcmp): no case, accents or "The ". Filled up with 0.
void GameTable_SortKey(uint16_t Title, const char *pFileName, char *pKey, size_t Size);

const char *GameTable_Title(uint16_t Title);
const char *GameTable_Maker(uint16_t Maker);
const char *GameTable_Genre(uint8_t Genre);     // English, a text of the menu
uint16_t GameTable_NumMakers(void);             // 1...
uint8_t GameTable_NumGenres(void);              // 1...
uint32_t GameTable_Id(void);
