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
#include "game_table.h"
#include "games.h"
#include "osd_shared.h"
#include "rom_folders.h"

#include "nvs.h"
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static const char *const RomDirectory = ROM_BROWSER_ROOT;
static const char *const ConsoleDirectory = ROM_BROWSER_ROOT "/" ROM_GB_FOLDER;
enum { kPathSize = 320, kSavePathReserve = 5 };
static char CurrentDirectory[kPathSize] = ROM_BROWSER_ROOT;

typedef struct {
    char *pName;
    bool Directory;
    bool Console;           // in the console's folder, shown together with BACKUPS
    bool GbMode;            // in GAME BOY MODE (gb_mode.h)
    bool Brackets, Twin;    // (GameTable_ShownName)
    uint16_t Title;         // 0: its file name
    uint16_t Release;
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

// As shown: by title.
static int CompareTitles(const void *pLeft, const void *pRight)
{
    const RomEntry_t *Left = pLeft, *Right = pRight;
    if (Left->Directory != Right->Directory) return Left->Directory ? -1 : 1;
    if (Left->Directory) return strcasecmp(Left->pName, Right->pName);
    char a[64], b[64];
    GameTable_SortKey(Left->Title, Left->pName, a, sizeof(a));
    GameTable_SortKey(Right->Title, Right->pName, b, sizeof(b));
    const int d = memcmp(a, b, sizeof(a));
    return d != 0 ? d : strcasecmp(Left->pName, Right->pName);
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

static esp_err_t AppendName(const char *pName, bool Directory, bool Console)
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
    Catalog.pEntries[Catalog.Count].Brackets = Catalog.pEntries[Catalog.Count].Twin = false;
    Catalog.pEntries[Catalog.Count].Title = Catalog.pEntries[Catalog.Count].Release = 0;
    Catalog.pEntries[Catalog.Count].Console = Console;
    Catalog.pEntries[Catalog.Count++].Directory = Directory;
    return ESP_OK;
}

static bool AtRoot(void)
{
    return strcmp(CurrentDirectory, RomDirectory) == 0;
}

// The folder an entry is in.
static const char *DirectoryOf(const RomEntry_t *pEntry)
{
    return AtRoot() && pEntry->Console ? ConsoleDirectory : CurrentDirectory;
}

// An entry's path below BACKUPS.
static bool PathBelow(const RomEntry_t *pEntry, char *pOut, size_t Size)
{
    const char *pSub = DirectoryOf(pEntry) + strlen(RomDirectory);      // "" or "/Folder/..."
    if (*pSub == '/') ++pSub;
    const int n = *pSub != '\0' ? snprintf(pOut, Size, "%s/%s", pSub, pEntry->pName) : snprintf(pOut, Size, "%s", pEntry->pName);
    return n > 0 && n < (int)Size;
}

// The title of a game in the open folder. The entries are sorted by file name.
static void OnTitle(const char *pPath, uint16_t Title, uint16_t Release, bool Brackets, void *pArg)
{
    (void)pArg;
    const char *const pSlash = strrchr(pPath, '/');
    const RomEntry_t Key = {.pName = (char *)(pSlash != NULL ? pSlash + 1 : pPath)};
    const size_t Folder = pSlash != NULL ? (size_t)(pSlash - pPath) : 0;
    const char *pOpen = CurrentDirectory + strlen(RomDirectory);
    if (*pOpen == '/') ++pOpen;
    const bool Here = strlen(pOpen) == Folder && strncasecmp(pOpen, pPath, Folder) == 0;
    const bool Console = AtRoot() && Folder == sizeof(ROM_GB_FOLDER) - 1 && strncasecmp(pPath, ROM_GB_FOLDER, Folder) == 0;
    if (!Here && !Console) return;
    RomEntry_t *e = bsearch(&Key, Catalog.pEntries, Catalog.Count, sizeof(Key), CompareNames);
    if (e == NULL) return;
    // The same name can be in BACKUPS and in the console's folder.
    while (e > Catalog.pEntries && CompareNames(&e[-1], &Key) == 0) --e;
    for (; e < Catalog.pEntries + Catalog.Count && CompareNames(e, &Key) == 0; ++e)
        if (e->Console == Console) { e->Title = Title; e->Release = Release; e->Brackets = Brackets; }
}

static void ReadTitles(void)
{
    if (Catalog.Count == 0) return;
    qsort(Catalog.pEntries, Catalog.Count, sizeof(*Catalog.pEntries), CompareNames);
    Games_EachTitle(OnTitle, NULL);
    qsort(Catalog.pEntries, Catalog.Count, sizeof(*Catalog.pEntries), CompareTitles);
    for (size_t k = 0; k < Catalog.Count; ++k)
    {
        RomEntry_t *const e = Catalog.pEntries;
        e[k].Twin = e[k].Title != 0 && ((k > 0 && e[k - 1].Title == e[k].Title) || (k + 1 < Catalog.Count && e[k + 1].Title == e[k].Title));
    }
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
            if (!Catalog.pEntries[i].Directory && PathBelow(&Catalog.pEntries[i], Below, sizeof(Below)) &&
                strcasecmp(RomFolders_SkipConsole(Below), Line) == 0)
                Catalog.pEntries[i].GbMode = true;
    }
    fclose(f);
}

static esp_err_t ReadFolder(DIR *pDirectory, const char *pFolder, bool Console)
{
    esp_err_t Result = ESP_OK;
    struct dirent *pEntry;
    while ((pEntry = readdir(pDirectory)) != NULL)
    {
        if (strcmp(pEntry->d_name, ".") == 0 || strcmp(pEntry->d_name, "..") == 0)
        {
            continue;
        }

        char Path[kPathSize];
        const int Length = snprintf(Path, sizeof(Path), "%s/%s", pFolder, pEntry->d_name);
        struct stat Stat;
        if (Length < 0 || Length >= (int)sizeof(Path) ||
            stat(Path, &Stat) != 0)
        {
            continue;
        }
        const bool Directory = S_ISDIR(Stat.st_mode);
        if (!Directory && (!S_ISREG(Stat.st_mode) || !IsRomName(pEntry->d_name) ||
                           Length + kSavePathReserve >= kPathSize)) continue;
        // What is in the console's folder is shown right here.
        if (Directory && !Console && AtRoot() && strcasecmp(pEntry->d_name, ROM_GB_FOLDER) == 0) continue;
        Result = AppendName(pEntry->d_name, Directory, Console);
        if (Result != ESP_OK)
        {
            break;
        }
    }
    if (closedir(pDirectory) != 0 && Result == ESP_OK)
    {
        Result = ESP_FAIL;
    }
    return Result;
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

    Result = ReadFolder(pDirectory, CurrentDirectory, false);
    if (Result == ESP_OK && AtRoot() && (pDirectory = opendir(ConsoleDirectory)) != NULL)
        Result = ReadFolder(pDirectory, ConsoleDirectory, true);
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

    ReadTitles();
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
    const int Length = snprintf(Path, sizeof(Path), "%s/%s", DirectoryOf(&Catalog.pEntries[Index]),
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
    if (strcasecmp(CurrentDirectory, ConsoleDirectory) == 0) strcpy(CurrentDirectory, RomDirectory);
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

// ---------------------------------------------------------------------------
// The lists
// ---------------------------------------------------------------------------
// SD GAMES shows all games by folder (above), or those of one kind, or groups
// of them (games.h). A row at the top says which and leads to the choice:
//
//   Show: Game Boy  <->  All games / Game Boy / ... / Makers / ...
//   Exit Game            (while one runs)
//   the games, or groups with their games
// ---------------------------------------------------------------------------
static const char *const kViewNames[kNumGamesViews] = {
    [kGamesView_All] = "All games",       [kGamesView_GameBoy] = "Game Boy", [kGamesView_Color] = "Game Boy Color",
    [kGamesView_Dual] = "Dual mode",      [kGamesView_ColorOnly] = "Color only",
    [kGamesView_Makers] = "Makers",       [kGamesView_Genres] = "Genres",
    [kGamesView_Years] = "Years",         [kGamesView_Players] = "Players",
};
static const char *const kStopName = "Exit Game";
static const char *const kMoveName = "Move games", *const kRenameName = "Rename games";
static const char *const kNvsNamespace = "games";

enum { kRowCache = 8 };
typedef struct {
    size_t Index;                       // SIZE_MAX: empty
    bool GbMode;
    uint32_t Key;                       // (Games_RowOf)
    char Text[kPathSize - sizeof(ROM_BROWSER_ROOT)];    // a game's path below BACKUPS, or a group
    char Name[160];                     // what a game is shown as
} CachedRow_t;

static struct {
    enum { kPlace_List, kPlace_Group, kPlace_Choice } Place;
    GamesView_t View;
    bool ViewLoaded;
    int Group;
    size_t Count;                       // games or groups (not in the folders)
    CachedRow_t *pRows;
    size_t NextRow;
    uint32_t Changes;                   // what the groups were counted from
    uint32_t CountedAt;
    uint32_t Listings;                  // what the titles are from
    bool Waiting;                       // for the list of games
    bool NoGames;
    bool CanMove, CanRename, Moving, Renaming;
    enum { kAsk_Nothing, kAsk_Move, kAsk_Rename } Ask;
    const char *pMessage;
} L;

static uint8_t LoadU8(const char *pKey, uint8_t Default)
{
    nvs_handle_t Handle;
    if (nvs_open(kNvsNamespace, NVS_READONLY, &Handle) != ESP_OK) return Default;
    (void)nvs_get_u8(Handle, pKey, &Default);
    nvs_close(Handle);
    return Default;
}
static void SaveU8(const char *pKey, uint8_t Value)
{
    nvs_handle_t Handle;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &Handle) != ESP_OK) return;
    (void)nvs_set_u8(Handle, pKey, Value);
    (void)nvs_commit(Handle);
    nvs_close(Handle);
}

static uint32_t LoadU32(const char *pKey, uint32_t Default)
{
    nvs_handle_t Handle;
    if (nvs_open(kNvsNamespace, NVS_READONLY, &Handle) != ESP_OK) return Default;
    (void)nvs_get_u32(Handle, pKey, &Default);
    nvs_close(Handle);
    return Default;
}
static void SaveU32(const char *pKey, uint32_t Value)
{
    nvs_handle_t Handle;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &Handle) != ESP_OK) return;
    (void)nvs_set_u32(Handle, pKey, Value);
    (void)nvs_commit(Handle);
    nvs_close(Handle);
}

static bool Folders(void) { return L.Place == kPlace_List && L.View == kGamesView_All; }
static bool Groups(void) { return L.Place == kPlace_List && L.View >= kGamesView_Makers; }

static void ForgetRows(void)
{
    for (size_t k = 0; L.pRows != NULL && k < kRowCache; ++k) L.pRows[k].Index = SIZE_MAX;
}

static const char *GroupName(int Group, char *pOut, size_t Size)
{
    if (Group == 0) return Tr("Unknown");
    switch (L.View)
    {
        case kGamesView_Makers:  return GameTable_Maker((uint16_t)Group);
        case kGamesView_Genres:  return Tr(GameTable_Genre((uint8_t)Group));
        case kGamesView_Players:
            if (Group == 1) return Tr("1 player");
            snprintf(pOut, Size, Tr("%u players"), (unsigned)Group);
            return pOut;
        default:
            snprintf(pOut, Size, "%d", 1970 + Group);
            return pOut;
    }
}

// A row of a list that isn't folders. The last few are kept.
static CachedRow_t *RowAt(size_t Index)
{
    if (L.pRows == NULL || Index >= L.Count) return NULL;
    for (size_t k = 0; k < kRowCache; ++k) if (L.pRows[k].Index == Index) return &L.pRows[k];
    CachedRow_t *const r = &L.pRows[L.NextRow++ % kRowCache];
    r->Index = SIZE_MAX;
    r->GbMode = false;
    if (Groups())
    {
        int Group;
        uint32_t Games;
        char Text[40];
        if (!Games_GroupAt(Index, &Group, &Games)) return NULL;
        snprintf(r->Text, sizeof(r->Text), "%s (%lu)", GroupName(Group, Text, sizeof(Text)), (unsigned long)Games);
    }
    else
    {
        if (!Games_At(Index, r->Text, sizeof(r->Text), r->Name, sizeof(r->Name), &r->Key)) return NULL;
        r->GbMode = GbMode_IsOn(GB_MODE_LIST, RomFolders_SkipConsole(r->Text));
    }
    r->Index = Index;
    return r;
}

// ---------------------------------------------------------------------------
// The rows above the list: "EXIT GAME" while a game runs (SD card or
// cartridge). An SD game saves its battery save and clock first (switching
// saves it); then HOME's built-in ROM runs and the HOME screen comes up
// (home.c). Below it "Show: ...".
// ---------------------------------------------------------------------------
static bool StopRow;

static bool ShowRow(void)
{
    if (L.Place != kPlace_List || L.NoGames) return false;
    return L.View != kGamesView_All || (AtRoot() && Catalog.Count > 0);
}

static size_t ListCount(void)
{
    if (L.Place == kPlace_Choice) return kNumGamesViews + (L.CanMove ? 1 : 0) + (L.CanRename ? 1 : 0);
    return Folders() ? Catalog.Count : L.Count;
}

// The list's own row (*pIndex), or which of the rows above it.
static RomRow_t KindOf(size_t *pIndex)
{
    if (StopRow && (*pIndex)-- == 0) return kRomRow_Exit;
    if (ShowRow() && (*pIndex)-- == 0) return kRomRow_Show;
    if (*pIndex >= ListCount()) return kRomRow_None;
    if (L.Place == kPlace_Choice) return *pIndex == (size_t)L.View ? kRomRow_Chosen : kRomRow_Choice;
    if (Groups()) return kRomRow_Group;
    return Folders() && IsDirectory(*pIndex) ? kRomRow_Folder : kRomRow_Game;
}
static RomRow_t MenuRowKind(size_t Index) { return KindOf(&Index); }

static size_t RowsAbove(void) { return (StopRow ? 1 : 0) + (ShowRow() ? 1 : 0); }

static void CountRows(size_t *pCount)
{
    // In every folder: the list reopens in the folder the game came from.
    StopRow = Home_CanExitGame();
    *pCount = ListCount() + RowsAbove();
}

static esp_err_t OpenView(void)
{
    if (L.pRows == NULL && (L.pRows = malloc(kRowCache * sizeof(*L.pRows))) == NULL) return ESP_ERR_NO_MEM;
    ForgetRows();
    L.Changes = Games_Changes();
    L.CountedAt = (uint32_t)xTaskGetTickCount();
    return Games_SetList(L.View, L.Place == kPlace_Group ? L.Group : kGames_NoGroup, &L.Count);
}

static void CloseLists(void)
{
    CloseCatalog();
    free(L.pRows);
    L.pRows = NULL;
    L.Count = 0;
}

static esp_err_t MenuOpen(size_t *pCount)
{
    if (!L.ViewLoaded)
    {
        const uint8_t View = LoadU8("view", kGamesView_All);
        L.View = View < kNumGamesViews ? (GamesView_t)View : kGamesView_All;
        L.ViewLoaded = true;
    }
    CloseLists();
    L.NoGames = false;
    if (!L.Waiting) Games_Open();
    uint32_t Done, Total;
    esp_err_t Error, Result = ESP_OK;
    const GamesState_t State = Games_GetState(&Done, &Total, &Error);
    if (State == kGames_Moving || State == kGames_Renaming || (State == kGames_Checking && !Folders() && L.Place != kPlace_Choice))
    {
        L.Waiting = true;
        *pCount = 0;
        return ESP_ERR_NOT_FINISHED;
    }
    L.Waiting = false;
    if (L.Moving)
    {
        uint32_t Moved, Left;
        Games_MoveResult(&Moved, &Left);
        // Those left over stay as they are; asks again when there are more.
        if (L.Renaming) SaveU32("nameleft", Left);
        L.pMessage = L.Renaming ? (Left != 0 ? "Not all renamed" : Moved != 0 ? "Games renamed" : "Could not rename")
                   : Left != 0 ? "Name taken: not all moved" : Moved != 0 ? "Games moved" : "Could not move";
        L.Moving = L.Renaming = false;
    }
    if (L.Place != kPlace_Choice && !Folders())
    {
        if (State == kGames_Empty) L.NoGames = true;
        else if (State == kGames_Failed)
        {
            if (Error != ESP_ERR_NOT_FOUND && Error != ESP_ERR_TIMEOUT)
            {
                // No room on the card for the list, say: the folders always work.
                L.Place = kPlace_List;
                L.View = kGamesView_All;
                L.pMessage = "Couldn't list games";
            }
            else Result = Error;
        }
        else Result = OpenView();
    }
    if (Result == ESP_OK && Folders()) Result = OpenCatalog(pCount);
    // Without a readable SD card the list is only "Exit Game": a cartridge
    // can be left too.
    if (Result != ESP_OK)
    {
        L.NoGames = true;
        L.Count = 0;
        CloseCatalog();
    }
    L.Listings = Games_Listings();
    CountRows(pCount);
    if (Result != ESP_OK) *pCount = StopRow ? 1 : 0;
    return Result;
}

static void MenuClose(void)
{
    CloseLists();
    if (L.Place == kPlace_Choice) L.Place = kPlace_List;
    L.Waiting = false;
    L.Ask = kAsk_Nothing;
    L.pMessage = NULL;
    Games_Close();
}

// Text for the screen while Open isn't finished. false: open again.
static bool MenuBusy(char *pText, size_t Size)
{
    uint32_t Done, Total;
    esp_err_t Error;
    const GamesState_t State = Games_GetState(&Done, &Total, &Error);
    if (State != kGames_Moving && State != kGames_Renaming && State != kGames_Checking) return false;
    if (State == kGames_Checking && Folders()) return false;
    const char *const pWhat = Tr(State == kGames_Moving ? "Moving games" : State == kGames_Renaming ? "Renaming games" : "Listing games");
    if (Total > 0) snprintf(pText, Size, "%s\n%lu/%lu", pWhat, (unsigned long)Done, (unsigned long)Total);
    else snprintf(pText, Size, "%s", pWhat);
    return true;
}

// A game was started or left since the list was read (PLAY CARTRIDGE does so
// with the list already open): the entry follows, without reading the card.
// And the groups fill while new games are being read.
static bool MenuUpdateRows(size_t *pCount, size_t *pSelected)
{
    if (L.Waiting) return false;
    if (StopRow != Home_CanExitGame())
    {
        const bool Listed = ListCount() + (ShowRow() ? 1 : 0) > 0;
        CountRows(pCount);
        if (StopRow) { if (Listed) ++*pSelected; }
        else if (*pSelected > 0) --*pSelected;
        return true;
    }
    if (L.NoGames || L.Place == kPlace_Choice) return false;
    const bool Listed = L.Listings != Games_Listings();
    if (Folders())
    {
        // The titles are there, or there are better ones.
        if (!Listed) return false;
        L.Listings = Games_Listings();
        const size_t Above = RowsAbove();
        const char *const pName = *pSelected >= Above ? NameAt(*pSelected - Above) : NULL;
        ReadTitles();
        for (size_t k = 0; pName != NULL && k < Catalog.Count; ++k)
            if (Catalog.pEntries[k].pName == pName) *pSelected = Above + k;
        CountRows(pCount);
        return true;
    }
    if (!Listed && L.Changes == Games_Changes()) return false;
    uint32_t Done, Total;
    if (!Listed && Games_IsReading(&Done, &Total) && (uint32_t)(xTaskGetTickCount() - L.CountedAt) < pdMS_TO_TICKS(2000)) return false;
    L.Listings = Games_Listings();
    if (!Groups())
    {
        const size_t Above = RowsAbove(), Row = *pSelected >= Above ? *pSelected - Above : 0;
        const CachedRow_t *const r = *pSelected >= Above ? RowAt(Row) : NULL;
        const uint32_t Key = r != NULL ? r->Key : 0;
        if (OpenView() != ESP_OK) return false;
        if (*pSelected >= Above) *pSelected = Above + Games_RowOf(Key, Row);
        CountRows(pCount);
        return true;
    }
    int Group = -1;
    uint32_t Games;
    const size_t Above = RowsAbove();
    if (*pSelected >= Above) (void)Games_GroupAt(*pSelected - Above, &Group, &Games);
    if (OpenView() != ESP_OK) return false;
    if (Group >= 0) *pSelected = Above + Games_IndexOf(Group);
    CountRows(pCount);
    return true;
}

static const char *MenuNameAt(size_t Index)
{
    switch (KindOf(&Index))
    {
        case kRomRow_Exit:   return kStopName;
        case kRomRow_Show:   return kViewNames[L.View];
        case kRomRow_Chosen:
        case kRomRow_Choice: return Index < kNumGamesViews ? kViewNames[Index] : L.CanMove && Index == kNumGamesViews ? kMoveName : kRenameName;
        case kRomRow_None:   return NULL;
        default: break;
    }
    if (Folders())
    {
        const RomEntry_t *const e = &Catalog.pEntries[Index];
        if (e->Directory) return e->pName;
        static char Name[256];
        GameTable_ShownName(e->Title, e->Release, e->Brackets, e->Twin, e->pName, Name, sizeof(Name));
        return Name;
    }
    const CachedRow_t *const r = RowAt(Index);
    return r == NULL ? "?" : Groups() ? r->Text : r->Name;
}

static bool MenuIsDirectory(size_t Index)
{
    const RomRow_t Kind = KindOf(&Index);
    return Kind != kRomRow_Game && Kind != kRomRow_Exit && Kind != kRomRow_None;
}

static bool MenuAtRoot(void)
{
    return L.NoGames || (Folders() && AtRoot());
}

static esp_err_t MenuEnter(size_t Index, size_t *pCount, size_t *pSelected)
{
    uint32_t Games, Which;
    switch (KindOf(&Index))
    {
        case kRomRow_Show:
            L.Place = kPlace_Choice;
            L.CanMove = Games_CanMove();
            L.CanRename = Games_CanRename(&Games, &Which) && Games > 0;
            CountRows(pCount);
            *pSelected = RowsAbove() + (size_t)L.View;
            return ESP_OK;
        case kRomRow_Chosen:
        case kRomRow_Choice:
            if (Index >= kNumGamesViews)
            {
                // Not while a game runs: its save is where it was started from.
                if (Games_SdGameRuns()) { L.pMessage = "Exit your game first"; CountRows(pCount); *pSelected = RowsAbove() + Index; return ESP_OK; }
                L.Ask = L.CanMove && Index == kNumGamesViews ? kAsk_Move : kAsk_Rename;
            }
            else if (L.View != (GamesView_t)Index)
            {
                L.View = (GamesView_t)Index;
                SaveU8("view", (uint8_t)L.View);
            }
            L.Place = kPlace_List;
            return MenuOpen(pCount);
        case kRomRow_Group:
        {
            uint32_t Games;
            if (!Games_GroupAt(Index, &L.Group, &Games)) return ESP_ERR_INVALID_ARG;
            L.Place = kPlace_Group;
            return MenuOpen(pCount);
        }
        case kRomRow_Folder:
        {
            const esp_err_t Result = EnterDirectory(Index, pCount);
            CountRows(pCount);
            if (Result != ESP_OK) *pCount = StopRow ? 1 : 0;
            return Result;
        }
        default: return ESP_ERR_INVALID_ARG;
    }
}

static esp_err_t MenuParent(size_t *pCount, size_t *pSelected)
{
    if (Folders())
    {
        const esp_err_t Result = ParentDirectory(pCount, pSelected);
        CountRows(pCount);
        if (Result != ESP_OK) *pCount = StopRow ? 1 : 0;
        else *pSelected += RowsAbove();
        return Result;
    }
    if (L.Place == kPlace_Group)
    {
        L.Place = kPlace_List;
        const esp_err_t Result = MenuOpen(pCount);
        if (Result == ESP_OK && Groups()) *pSelected = RowsAbove() + Games_IndexOf(L.Group);
        return Result;
    }
    if (L.Place == kPlace_List) return MenuEnter(StopRow ? 1 : 0, pCount, pSelected);      // "Show: ..."
    L.Place = kPlace_List;
    return MenuOpen(pCount);
}

// The path below BACKUPS of the game in a row.
static bool GamePath(size_t Index, char *pBelow, size_t Size)
{
    if (KindOf(&Index) != kRomRow_Game) return false;
    if (Folders()) return PathBelow(&Catalog.pEntries[Index], pBelow, Size);
    const CachedRow_t *const r = RowAt(Index);
    return r != NULL && snprintf(pBelow, Size, "%s", r->Text) < (int)Size;
}

static bool MenuGbModeAt(size_t Index)
{
    if (KindOf(&Index) != kRomRow_Game) return false;
    if (Folders()) return Catalog.pEntries[Index].GbMode;
    const CachedRow_t *const r = RowAt(Index);
    return r != NULL && r->GbMode;
}

static RomGbMode_t MenuToggleGbMode(size_t Index, bool Force)
{
    char Path[kPathSize], Below[kPathSize - sizeof(ROM_BROWSER_ROOT)];
    if (!GamePath(Index, Below, sizeof(Below))) return kRomGbMode_Failed;
    snprintf(Path, sizeof(Path), "%s/%s", ROM_BROWSER_ROOT, Below);
    (void)KindOf(&Index);
    bool *const pOn = Folders() ? &Catalog.pEntries[Index].GbMode : &RowAt(Index)->GbMode;

    sdmmc_card_t *pCard = NULL;
    if (SDCard_Mount(&pCard) != ESP_OK) return kRomGbMode_Failed;
    RomGbMode_t Result = kRomGbMode_Failed;
    uint8_t Header[0x150];
    FILE *pRom = fopen(Path, "rb");
    const bool Read = pRom != NULL && fread(Header, sizeof(Header), 1, pRom) == 1;
    if (pRom != NULL) fclose(pRom);
    if (Read)
    {
        const char *const pSlash = strrchr(Path, '/');
        const GbModeKind_t Kind = GameTable_Kind(Header, sizeof(Header), pSlash + 1);
        switch (Kind)
        {
            case kGbMode_GameBoy:   Result = kRomGbMode_AlreadyGb; break;
            case kGbMode_ColorOnly:
                // Turning one off needs no asking; turning it on does.
                if (!*pOn && !Force) { Result = kRomGbMode_ColorOnly; break; }
                // fall through
            case kGbMode_Dual:
                if (GbMode_Set(GB_MODE_LIST, RomFolders_SkipConsole(Below), !*pOn))
                {
                    *pOn = !*pOn;
                    Result = !*pOn ? kRomGbMode_Off : Kind == kGbMode_ColorOnly ? kRomGbMode_Forced : kRomGbMode_On;
                }
                break;
            default: break;
        }
    }
    (void)SDCard_Unmount(pCard);
    printf("ROM_BROWSER_GB_MODE name=\"%s\" result=%d\n", Below, (int)Result);
    return Result;
}

static esp_err_t MenuStart(size_t Index)
{
    size_t Row = Index;
    if (KindOf(&Row) == kRomRow_Exit)
    {
        return Home_ExitGame();
    }
    char Path[kPathSize], Below[kPathSize - sizeof(ROM_BROWSER_ROOT)];
    if (!GamePath(Index, Below, sizeof(Below))) return ESP_ERR_INVALID_ARG;
    printf("ROM_BROWSER_LOAD name=\"%s\"\n", Below);
    const int Length = snprintf(Path, sizeof(Path), "%s/%s", ROM_BROWSER_ROOT, Below);
    if (Length < 0 || Length + kSavePathReserve >= (int)sizeof(Path)) return ESP_ERR_INVALID_SIZE;
    Home_BeforeGameStart();     // no game was running (HOME): let the core go first
    return VirtualCart_Start(Path);
}

static bool MenuCanJump(void) { return !L.NoGames && !L.Waiting && L.Place != kPlace_Choice && !Folders(); }

static size_t MenuJump(size_t Index, bool Forward)
{
    const size_t Above = RowsAbove();
    if (Index < Above) return Forward && L.Count > 0 ? Above : Index;
    return L.Count > 0 ? Above + Games_Jump(Index - Above, Forward) : Index;
}

static bool MenuReading(uint32_t *pDone, uint32_t *pTotal)
{
    return Games_IsReading(pDone, pTotal);
}

static esp_err_t MenuDetails(size_t Index, RomDetails_t *d)
{
    char Below[kPathSize - sizeof(ROM_BROWSER_ROOT)];
    memset(d, 0, sizeof(*d));
    if (!GamePath(Index, Below, sizeof(Below))) return ESP_ERR_INVALID_ARG;
    GameDetails_t *g = malloc(sizeof(GameDetails_t));
    if (g == NULL) return ESP_ERR_NO_MEM;
    esp_err_t Result = Games_Details(Below, g);
    if (Result == ESP_ERR_NOT_FOUND) Result = ESP_OK;       // just not in the list
    snprintf(d->Title, sizeof(d->Title), "%s", g->Title);
    snprintf(d->Developer, sizeof(d->Developer), "%s", g->Developer);
    snprintf(d->Publisher, sizeof(d->Publisher), "%s", g->Publisher);
    snprintf(d->Release, sizeof(d->Release), "%s", g->Release);
    d->pGenre = g->pGenre;
    d->Year = g->Year;
    d->Month = g->Month;
    d->Day = g->Day;
    d->Players = g->Players;
    d->Chromatic = g->Chromatic;
    d->pKind = g->Kind == kGbMode_Dual ? kViewNames[kGamesView_Dual] : g->Kind == kGbMode_ColorOnly ? kViewNames[kGamesView_ColorOnly] : "";
    d->pListedAs = g->Kind == kGbMode_Unknown ? "" : kViewNames[g->GameBoy ? kGamesView_GameBoy : kGamesView_Color];
    d->CanSwitch = g->Kind == kGbMode_Dual || g->Kind == kGbMode_ColorOnly;
    d->Pending = g->Pending;
    free(g);
    return Result;
}

static esp_err_t MenuSwitchType(size_t Index)
{
    char Below[kPathSize - sizeof(ROM_BROWSER_ROOT)];
    if (!GamePath(Index, Below, sizeof(Below))) return ESP_ERR_INVALID_ARG;
    GameDetails_t *g = malloc(sizeof(GameDetails_t));
    if (g == NULL) return ESP_ERR_NO_MEM;
    esp_err_t Result = Games_Details(Below, g);
    if (Result == ESP_OK) Result = Games_SetGameBoy(Below, !g->GameBoy);
    free(g);
    return Result;
}

// What to ask before the list comes up, or NULL. Games from before there were
// console folders: offers once to move them. Files with another name than
// their game's: offers to rename them, again only when there are new ones.
static const char *MenuQuestion(void)
{
    if (L.Ask == kAsk_Nothing)
    {
        uint32_t Which, Games;
        if (L.Place != kPlace_List || L.NoGames || Games_SdGameRuns() || VirtualCart_IsBusy()) return NULL;
        if (LoadU8("moved", 0) == 0 && Games_CanMove()) L.Ask = kAsk_Move;
        else if (Games_CanRename(&Games, &Which) && Games > 0)
        {
            const uint32_t Known = LoadU32("nameleft", 0);
            if (Which == LoadU32("nameasked", 0) || Games <= Known)
            {
                if (Games < Known) SaveU32("nameleft", Games);        // (some are gone: the next one is new)
                return NULL;
            }
            L.Ask = kAsk_Rename;
        }
        else return NULL;
    }
    return L.Ask == kAsk_Move ? "Move your games and\nsaves into the folder\nGame Boy (Color)?"
                              : "Name your files like\nthe games? Saves are\nrenamed as well.";
}

static void MenuAnswer(bool Yes)
{
    const bool Rename = L.Ask == kAsk_Rename;
    L.Ask = kAsk_Nothing;
    if (Rename)
    {
        // The ones that stay as they are don't have to be asked about again.
        uint32_t Games, Which;
        (void)Games_CanRename(&Games, &Which);
        SaveU32("nameleft", Yes ? 0 : Games);
        SaveU32("nameasked", Yes ? 0 : Which);
    }
    else SaveU8("moved", 1);
    if (!Yes) return;
    CloseLists();
    L.Moving = L.Waiting = true;
    L.Renaming = Rename;
    if (Rename) { Games_Rename(); return; }
    strcpy(CurrentDirectory, RomDirectory);
    Games_Move();
}

static const char *MenuMessage(void)
{
    const char *const p = L.pMessage;
    L.pMessage = NULL;
    return p;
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
        .Busy = MenuBusy,
        .RowKind = MenuRowKind,
        .NameAt = MenuNameAt,
        .Close = MenuClose,
        .Start = MenuStart,
        .UpdateRows = MenuUpdateRows,
        .IsDirectory = MenuIsDirectory,
        .Enter = MenuEnter,
        .Parent = MenuParent,
        .AtRoot = MenuAtRoot,
        .CanJump = MenuCanJump,
        .Jump = MenuJump,
        .Reading = MenuReading,
        .Details = MenuDetails,
        .SwitchType = MenuSwitchType,
        .Question = MenuQuestion,
        .Answer = MenuAnswer,
        .Message = MenuMessage,
        .GbModeAt = MenuGbModeAt,
        .ToggleGbMode = MenuToggleGbMode,
    };
    RomBrowserUI_RegisterDataSource(&Source);
    return ESP_OK;
}
