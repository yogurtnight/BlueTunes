#pragma once

// GAME BOY MODE for SD games: a Game Boy Color game that also works on the
// original Game Boy (a "dual mode" game, like Pokemon Gold/Silver or Link's
// Awakening DX) can be started the way an original Game Boy would start it,
// in the palette chosen for Game Boy games.
//
// The Chromatic's core is always a Game Boy Color. A Color starts any game
// whose header doesn't ask for Color features in its "Game Boy mode" (as it
// does for original Game Boy games), so the copy loaded into the console has:
//   - the header's Color flag (0x143) cleared, and its checksum (0x14D)
//     fixed, so the boot ROM switches the core to Game Boy mode;
//   - the first instructions (0x100) changed to load A with 0x01, the value
//     an original Game Boy hands over (a Color hands over 0x11, and dual-mode
//     games pick their Color code from that), then jump where the game did.
// The ROM file on the SD card is never changed. Plain C, tested on a PC.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef GB_MODE_LIST
#define GB_MODE_LIST "/sdcard/CHROMAGIC/GBMODE.TXT"
#endif

typedef enum {
    kGbMode_Dual,           // Color game that also runs on a Game Boy: can switch
    kGbMode_ColorOnly,      // needs a Color: would only show its "Color only" screen
    kGbMode_GameBoy,        // already an original Game Boy game
    kGbMode_Unknown,        // not a ROM we can read
} GbModeKind_t;

typedef enum {
    kGbPatch_Ok,
    kGbPatch_NotColor,      // already an original Game Boy game (or unreadable)
    kGbPatch_Entry,         // its first instructions aren't a jump we can redirect
} GbPatch_t;

// From the first 0x150 bytes of a ROM.
GbModeKind_t GbMode_Kind(const uint8_t *pHeader, size_t Size);

// Patches bank 0 (at least 0x150 bytes) in place. Color-only games are
// patched too (forced, on request: they show their own "Color only" screen,
// or whatever they do on a Game Boy); the menu asks before setting one.
GbPatch_t GbMode_Patch(uint8_t *pBank0, size_t Size);

// The list of games set to GAME BOY MODE: one ROM path per line, below the
// console's folder or BACKUPS (e.g. "Pokemon/Pokemon Silver.gbc"; see
// rom_folders.h), case ignored.
bool GbMode_IsOn(const char *pListPath, const char *pRomBelow);
bool GbMode_Set(const char *pListPath, const char *pRomBelow, bool On);
