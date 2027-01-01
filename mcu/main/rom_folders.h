#pragma once

// Where SD games are: one folder per console in BACKUPS (the folder
// ChroMagician uses). Games lying loose in BACKUPS are Game Boy (Color) games
// from before there were console folders; they are listed together.

#include <stddef.h>
#include <string.h>
#include <strings.h>

#ifndef ROM_BROWSER_ROOT
#define ROM_BROWSER_ROOT "/sdcard/CHROMAGIC/BACKUPS"
#endif
#define ROM_GB_FOLDER "Game Boy (Color)"

// Skips "Game Boy (Color)/" at the start of a path below BACKUPS. Lists such
// as GBMODE.TXT have the rest, so they stay right when a game moves there.
static inline const char *RomFolders_SkipConsole(const char *pBelow)
{
    const size_t n = sizeof(ROM_GB_FOLDER) - 1;
    return strncasecmp(pBelow, ROM_GB_FOLDER, n) == 0 && pBelow[n] == '/' ? pBelow + n + 1 : pBelow;
}

// Full path -> the path below its console's folder. NULL: not in BACKUPS.
static inline const char *RomFolders_ListName(const char *pPath)
{
    const size_t n = sizeof(ROM_BROWSER_ROOT) - 1;
    return strncasecmp(pPath, ROM_BROWSER_ROOT, n) == 0 && pPath[n] == '/' ? RomFolders_SkipConsole(pPath + n + 1) : NULL;
}
