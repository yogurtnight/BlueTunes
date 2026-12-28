#include "rom_browser.h"

#include "rom_browser_ui.h"
#include "button.h"
#include "fpga_tx.h"
#include "osd.h"
#include "sd_card.h"
#include "virtual_cart.h"
#include "home.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <dirent.h>
#include "gb_mode.h"

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#ifndef ROM_BROWSER_ROOT
#define ROM_BROWSER_ROOT "/sdcard/CHROMAGIC/BACKUPS"
#endif
static const char *const RomDirectory = ROM_BROWSER_ROOT;
enum { kPathSize = 320, kSavePathReserve = 5 };
static char CurrentDirectory[kPathSize] = ROM_BROWSER_ROOT;

typedef struct {
    char *pName;
    bool Directory;
    bool GbMode;            // in GAME BOY MODE (gb_mode.h)
} RomEntry_t;

typedef struct RomCatalog {
    RomEntry_t *pEntries;
    size_t Count;
} RomCatalog_t;

static RomCatalog_t Catalog;

static bool IsRomName(const char *pName)
{
    if (pName == NULL)
    {
        return false;
    }
    const char *pDot = strrchr(pName, '.');
    return pDot != NULL &&
           (strcasecmp(pDot, ".gb") == 0 || strcasecmp(pDot, ".gbc") == 0);
}

static int CompareNames(const void *pLeft, const void *pRight)
{
    const RomEntry_t *Left = pLeft, *Right = pRight;
    if (Left->Directory != Right->Directory) return Left->Directory ? -1 : 1;
    return strcasecmp(Left->pName, Right->pName);
}

static void CloseCatalog(void)
{
    for (size_t i = 0; i < Catalog.Count; ++i)
    {
        free(Catalog.pEntries[i].pName);
    }
    free(Catalog.pEntries);
    Catalog.pEntries = NULL;
    Catalog.Count = 0;
}

static esp_err_t AppendName(const char *pName, bool Directory)
{
    RomEntry_t *const pExpanded = realloc(
        Catalog.pEntries, (Catalog.Count + 1) * sizeof(*Catalog.pEntries));
    if (pExpanded == NULL)
    {
        return ESP_ERR_NO_MEM;
    }
    Catalog.pEntries = pExpanded;
    Catalog.pEntries[Catalog.Count].pName = strdup(pName);
    if (Catalog.pEntries[Catalog.Count].pName == NULL)
    {
        return ESP_ERR_NO_MEM;
    }
    Catalog.pEntries[Catalog.Count].GbMode = false;
    Catalog.pEntries[Catalog.Count++].Directory = Directory;
    return ESP_OK;
}

// The game's path below BACKUPS, as GBMODE.TXT lists it.
static bool PathBelow(const char *pName, char *pOut, size_t Size)
{
    const size_t RootLength = strlen(RomDirectory);
    const char *pSub = CurrentDirectory + RootLength;      // "" or "/Folder/..."
    if (*pSub == '/') ++pSub;
    const int n = *pSub != '\0' ? snprintf(pOut, Size, "%s/%s", pSub, pName) : snprintf(pOut, Size, "%s", pName);
    return n > 0 && n < (int)Size;
}

// Marks the listed games set to GAME BOY MODE (one read of the list).
static void MarkGbMode(void)
{
    FILE *f = fopen(GB_MODE_LIST, "r");
    if (f == NULL) return;
    char Line[kPathSize], Below[kPathSize];
    while (fgets(Line, sizeof(Line), f) != NULL)
    {
        size_t n = strlen(Line);
        while (n > 0 && (Line[n - 1] == '\n' || Line[n - 1] == '\r' || Line[n - 1] == ' ')) Line[--n] = '\0';
        if (n == 0) continue;
        for (size_t i = 0; i < Catalog.Count; ++i)
            if (!Catalog.pEntries[i].Directory && PathBelow(Catalog.pEntries[i].pName, Below, sizeof(Below)) &&
                strcasecmp(Below, Line) == 0)
                Catalog.pEntries[i].GbMode = true;
    }
    fclose(f);
}

static bool AtRoot(void)
{
    return strcmp(CurrentDirectory, RomDirectory) == 0;
}

static esp_err_t ReadCatalog(size_t *pCount, bool ResumeLocation)
{
    if (pCount == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }
    CloseCatalog();

    sdmmc_card_t *pCard = NULL;
    esp_err_t Result = SDCard_Mount(&pCard);
    if (Result != ESP_OK)
    {
        return Result;
    }

    DIR *pDirectory = opendir(CurrentDirectory);
    if (pDirectory == NULL && ResumeLocation && !AtRoot() &&
        (errno == ENOENT || errno == ENOTDIR))
    {
        strcpy(CurrentDirectory, RomDirectory);
        pDirectory = opendir(CurrentDirectory);
    }
    if (pDirectory == NULL)
    {
        Result = errno == ENOENT && AtRoot() ? ESP_OK : ESP_FAIL;
        goto Cleanup;
    }

    struct dirent *pEntry;
    while ((pEntry = readdir(pDirectory)) != NULL)
    {
        if (strcmp(pEntry->d_name, ".") == 0 || strcmp(pEntry->d_name, "..") == 0)
        {
            continue;
        }

        char Path[kPathSize];
        const int Length = snprintf(Path, sizeof(Path), "%s/%s", CurrentDirectory,
                                    pEntry->d_name);
        struct stat Stat;
        if (Length < 0 || Length >= (int)sizeof(Path) ||
            stat(Path, &Stat) != 0)
        {
            continue;
        }
        const bool Directory = S_ISDIR(Stat.st_mode);
        if (!Directory && (!S_ISREG(Stat.st_mode) || !IsRomName(pEntry->d_name) ||
                           Length + kSavePathReserve >= kPathSize)) continue;
        Result = AppendName(pEntry->d_name, Directory);
        if (Result != ESP_OK)
        {
            break;
        }
    }
    if (closedir(pDirectory) != 0 && Result == ESP_OK)
    {
        Result = ESP_FAIL;
    }
    if (Result == ESP_OK) MarkGbMode();

Cleanup:
    {
        const esp_err_t UnmountResult = SDCard_Unmount(pCard);
        if (Result == ESP_OK && UnmountResult != ESP_OK)
        {
            Result = UnmountResult;
        }
    }
    if (Result != ESP_OK)
    {
        CloseCatalog();
        return Result;
    }

    if (Catalog.Count > 1)
    {
        qsort(Catalog.pEntries, Catalog.Count, sizeof(*Catalog.pEntries),
              CompareNames);
    }
    *pCount = Catalog.Count;
    return ESP_OK;
}

static esp_err_t OpenCatalog(size_t *pCount)
{
    return ReadCatalog(pCount, true);
}

static const char *NameAt(size_t Index)
{
    return Index < Catalog.Count ? Catalog.pEntries[Index].pName : NULL;
}

static bool IsDirectory(size_t Index)
{
    return Index < Catalog.Count && Catalog.pEntries[Index].Directory;
}

static esp_err_t EnterDirectory(size_t Index, size_t *pCount)
{
    if (!IsDirectory(Index) || pCount == NULL) return ESP_ERR_INVALID_ARG;
    char Path[kPathSize];
    const int Length = snprintf(Path, sizeof(Path), "%s/%s", CurrentDirectory,
                                NameAt(Index));
    if (Length < 0 || Length >= (int)sizeof(Path)) return ESP_ERR_INVALID_SIZE;
    memcpy(CurrentDirectory, Path, Length + 1);
    return ReadCatalog(pCount, false);
}

static esp_err_t ParentDirectory(size_t *pCount, size_t *pSelected)
{
    if (AtRoot() || pCount == NULL || pSelected == NULL) return ESP_ERR_INVALID_ARG;
    char *pSlash = strrchr(CurrentDirectory, '/');
    char Previous[kPathSize];
    strcpy(Previous, pSlash + 1);
    *pSlash = '\0';
    const esp_err_t Result = ReadCatalog(pCount, false);
    *pSelected = 0;
    for (size_t Index = 0; Result == ESP_OK && Index < Catalog.Count; ++Index)
    {
        if (IsDirectory(Index) && strcmp(NameAt(Index), Previous) == 0)
        {
            *pSelected = Index;
            break;
        }
    }
    return Result;
}

static bool GbModeAt(size_t Index)
{
    return Index < Catalog.Count && Catalog.pEntries[Index].GbMode;
}

static RomGbMode_t ToggleGbMode(size_t Index, bool Force)
{
    if (Index >= Catalog.Count || Catalog.pEntries[Index].Directory) return kRomGbMode_Failed;
    RomEntry_t *pEntry = &Catalog.pEntries[Index];
    char Path[kPathSize], Below[kPathSize];
    const int Length = snprintf(Path, sizeof(Path), "%s/%s", CurrentDirectory, pEntry->pName);
    if (Length < 0 || Length >= (int)sizeof(Path) || !PathBelow(pEntry->pName, Below, sizeof(Below)))
        return kRomGbMode_Failed;

    sdmmc_card_t *pCard = NULL;
    if (SDCard_Mount(&pCard) != ESP_OK) return kRomGbMode_Failed;
    RomGbMode_t Result = kRomGbMode_Failed;
    uint8_t Header[0x150];
    FILE *pRom = fopen(Path, "rb");
    const bool Read = pRom != NULL && fread(Header, sizeof(Header), 1, pRom) == 1;
    if (pRom != NULL) fclose(pRom);
    if (Read)
    {
        switch (GbMode_Kind(Header, sizeof(Header)))
        {
            case kGbMode_GameBoy:   Result = kRomGbMode_AlreadyGb; break;
            case kGbMode_ColorOnly:
                // Turning one off needs no asking; turning it on does.
                if (!pEntry->GbMode && !Force) { Result = kRomGbMode_ColorOnly; break; }
                // fall through
            case kGbMode_Dual:
                if (GbMode_Set(GB_MODE_LIST, Below, !pEntry->GbMode))
                {
                    pEntry->GbMode = !pEntry->GbMode;
                    Result = !pEntry->GbMode ? kRomGbMode_Off
                           : GbMode_Kind(Header, sizeof(Header)) == kGbMode_ColorOnly ? kRomGbMode_Forced
                           : kRomGbMode_On;
                }
                break;
            default: break;
        }
    }
    (void)SDCard_Unmount(pCard);
    printf("ROM_BROWSER_GB_MODE name=\"%s\" result=%d\n", pEntry->pName, (int)Result);
    return Result;
}

static esp_err_t StartRom(const char *pName)
{
    printf("ROM_BROWSER_LOAD name=\"%s\"\n", pName != NULL ? pName : "");

    if (pName == NULL) return ESP_ERR_INVALID_ARG;
    char Path[kPathSize];
    const int Length = snprintf(Path, sizeof(Path), "%s/%s", CurrentDirectory, pName);
    if (Length < 0 || Length + kSavePathReserve >= (int)sizeof(Path)) return ESP_ERR_INVALID_SIZE;
    return VirtualCart_Start(Path);
}

// ---------------------------------------------------------------------------
// "EXIT GAME": while a game runs (SD card or cartridge), the top of the list
// gets an entry that stops it. An SD game saves its battery save and clock
// first (switching saves it); then HOME's built-in ROM runs and the HOME
// screen comes up (home.c). The menu wrappers below shift the real entries
// down by one while it is shown.
// ---------------------------------------------------------------------------
static const char *const kStopName = "Exit Game";
static bool StopRow;

static void UpdateStopRow(size_t *pCount)
{
    // In every folder: the list reopens in the folder the game came from.
    StopRow = Home_CanExitGame();
    printf("ROM_BROWSER game running=%d busy=%d\n", (int)StopRow, (int)VirtualCart_IsBusy());
    if (StopRow) ++*pCount;
}

static esp_err_t MenuOpen(size_t *pCount)
{
    // Without a readable SD card the list is only this entry: a cartridge
    // can be left too.
    const esp_err_t Result = OpenCatalog(pCount);
    if (Result != ESP_OK) *pCount = 0;
    UpdateStopRow(pCount);
    return Result;
}

// A game was started or left since the list was read (PLAY CARTRIDGE does so
// with the list already open): the entry follows, without reading the card.
static bool MenuUpdateRows(size_t *pCount)
{
    if (StopRow == Home_CanExitGame()) return false;
    *pCount = Catalog.Count;
    UpdateStopRow(pCount);
    return true;
}

static const char *MenuNameAt(size_t Index)
{
    if (StopRow) { if (Index == 0) return kStopName; --Index; }
    return NameAt(Index);
}

static bool MenuIsDirectory(size_t Index)
{
    if (StopRow) { if (Index == 0) return false; --Index; }
    return IsDirectory(Index);
}

static esp_err_t MenuEnter(size_t Index, size_t *pCount)
{
    if (StopRow) { if (Index == 0) return ESP_ERR_INVALID_ARG; --Index; }
    const esp_err_t Result = EnterDirectory(Index, pCount);
    if (Result != ESP_OK) *pCount = 0;
    UpdateStopRow(pCount);
    return Result;
}

static esp_err_t MenuParent(size_t *pCount, size_t *pSelected)
{
    const esp_err_t Result = ParentDirectory(pCount, pSelected);
    if (Result != ESP_OK) *pCount = 0;
    UpdateStopRow(pCount);
    if (StopRow && Result == ESP_OK) ++*pSelected;
    return Result;
}

static bool MenuGbModeAt(size_t Index)
{
    if (StopRow) { if (Index == 0) return false; --Index; }
    return GbModeAt(Index);
}

static RomGbMode_t MenuToggleGbMode(size_t Index, bool Force)
{
    if (StopRow) { if (Index == 0) return kRomGbMode_Failed; --Index; }
    return ToggleGbMode(Index, Force);
}

static esp_err_t MenuStart(const char *pName)
{
    if (StopRow && pName != NULL && strcmp(pName, kStopName) == 0)
    {
        return Home_ExitGame();
    }
    Home_BeforeGameStart();     // no game was running (HOME): let the core go first
    return StartRom(pName);
}

esp_err_t RomBrowser_CloseMenu(void)
{
    return OSD_IsVisible()
        ? FPGA_Tx_PulseButtons(kButtonBits_MenuEnAlt) : ESP_OK;
}

esp_err_t RomBrowser_Init(void)
{
    static const RomBrowserDataSource_t Source = {
        .Open = MenuOpen,
        .NameAt = MenuNameAt,
        .Close = CloseCatalog,
        .Start = MenuStart,
        .UpdateRows = MenuUpdateRows,
        .IsDirectory = MenuIsDirectory,
        .Enter = MenuEnter,
        .Parent = MenuParent,
        .AtRoot = AtRoot,
        .GbModeAt = MenuGbModeAt,
        .ToggleGbMode = MenuToggleGbMode,
    };
    RomBrowserUI_RegisterDataSource(&Source);
    return ESP_OK;
}
