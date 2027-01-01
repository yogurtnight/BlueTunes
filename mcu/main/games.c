#include "games.h"

#include "game_table.h"
#include "gb_mode.h"
#include "home.h"
#include "pc_backup_mode.h"
#include "rom_folders.h"
#include "sd_card.h"
#include "virtual_cart.h"

#include "esp_heap_caps.h"
#include "esp_rom_crc.h"
#include "ff.h"
#include "diskio_sdmmc.h"      // (after ff.h, whose types it uses)
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <fcntl.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef GAMES_FOLDER                // (a test's folder)
#define GAMES_FOLDER "/sdcard/CHROMAGIC"
#endif
#define INDEX_PATH GAMES_FOLDER "/.games1.bin"
#define INDEX_TEMP GAMES_FOLDER "/.games1.tmp"
#define TYPES_PATH GAMES_FOLDER "/GAMETYPE.TXT"
#define CONSOLE_PATH ROM_BROWSER_ROOT "/" ROM_GB_FOLDER
#define RENAMING_PATH GAMES_FOLDER "/.rename"     // the game that is being renamed
#define MOVING_PATH ROM_BROWSER_ROOT ".MOV"      // for a moment while everything moves

enum {
    kPathSize = 320,                // full paths, as in the browser...
    kSavePathReserve = 5,
    kBelowSize = kPathSize - sizeof(ROM_BROWSER_ROOT),
    kMaxDepth = 8,
    kMaxGames = 8192,
    kMarkStep = 64,
    kKeySize = 60,
    kMaxKeys = 208,                 // sorted at a time
    kMinKeys = 26,
    kReserve = 12 * 1024,           // RAM left for Bluetooth and the game
    kMaxTypes = 512,                // games someone has switched
    kLookAhead = 64,
    kRowBuffer = 16,
    kReadSize = 4096,
    kTaskStack = 6 * 1024,
    kTaskPriority = 2,              // below the music and the menu
};

// ---------------------------------------------------------------------------
// The index file
// ---------------------------------------------------------------------------
// Header, the games in folder order (GameHead_t and path), then a row for each
// in alphabetical order. Made under another name, so it is always complete.
// Only the CRC and what follows from it are filled in later, in place.
#define INDEX_MAGIC "BTGAM01"

typedef struct {
    char Magic[8];
    uint64_t Signature;             // of all names, sizes, dates
    uint32_t Table, Types;          // the database and GAMETYPE.TXT it was made with
    uint32_t Games, Rows;           // Rows: where they start
} Header_t;

typedef struct {
    uint16_t Size;                  // with the path
    uint8_t Kind;                   // GbModeKind_t
    uint8_t HaveCrc;
    uint32_t FileSize, FileTime;
    uint32_t Identity;              // of its header: the same wherever it is
    uint32_t Crc;
    char Title[16];                 // from its header
} GameHead_t;

typedef struct { GameHead_t H; char Path[kBelowSize]; } Game_t;

typedef struct {
    uint32_t At;                    // the game
    uint16_t Maker;
    uint8_t Known;                  // its CRC has been looked up
    uint8_t Kind;
    uint8_t GameBoy;
    uint8_t Genre, Year, Players;
    uint8_t Letter;
    uint8_t Flags;
    uint16_t Title;                 // what it is shown as (GameTable_Title)
} Row_t;
enum { kRow_ByHand = 1, kRow_Brackets = 2 };

typedef struct { uint32_t Identity; bool GameBoy; } Type_t;

static bool ReadAt(FILE *pFile, uint32_t At, void *pData, size_t Size)
{
    return fseek(pFile, (long)At, SEEK_SET) == 0 && fread(pData, Size, 1, pFile) == 1;
}
static bool WriteAt(FILE *pFile, uint32_t At, const void *pData, size_t Size)
{
    return fseek(pFile, (long)At, SEEK_SET) == 0 && fwrite(pData, Size, 1, pFile) == 1;
}
static bool ReadGame(FILE *pFile, Game_t *g)        // the next one
{
    if (fread(&g->H, sizeof(g->H), 1, pFile) != 1 || g->H.Size <= sizeof(g->H) + 1 || g->H.Size > sizeof(*g)) return false;
    const size_t n = g->H.Size - sizeof(g->H);
    return fread(g->Path, n, 1, pFile) == 1 && g->Path[n - 1] == '\0';
}
static bool ReadGameAt(FILE *pFile, uint32_t At, Game_t *g)
{
    return fseek(pFile, (long)At, SEEK_SET) == 0 && ReadGame(pFile, g);
}
static bool Sync(FILE *pFile) { return fflush(pFile) == 0 && fsync(fileno(pFile)) == 0; }

static const char *FileName(const char *pPath)
{
    const char *pSlash = strrchr(pPath, '/');
    return pSlash != NULL ? pSlash + 1 : pPath;
}
static bool IsRom(const char *pName)
{
    const char *pDot = strrchr(pName, '.');
    return pDot != NULL && (strcasecmp(pDot, ".gb") == 0 || strcasecmp(pDot, ".gbc") == 0);
}
static uint8_t Lower(char c) { return (uint8_t)(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c); }

// ---------------------------------------------------------------------------
// State. Lock: the index file, which the menu and the task below share.
// ---------------------------------------------------------------------------
static portMUX_TYPE StateLock = portMUX_INITIALIZER_UNLOCKED;
static StaticSemaphore_t LockStorage;
static SemaphoreHandle_t Lock;
static volatile bool Running, Checked, Changed, ListOpen, WantMove, WantRename, Reading;
static volatile bool RenamesKnown;
static bool Resort;                     // titles have changed (only the task)
static volatile GamesState_t State = kGames_Checking;
static volatile uint32_t Done, Total, ReadDone, ReadTotal, Changes, Listings, Moved, Left, Renames, RenamesWhich;
static volatile esp_err_t LastError;
static char Wanted[kBelowSize];         // someone looks at this game: read it first (under Lock)

static struct {
    sdmmc_card_t *pCard;
    FILE *pFile;
    Header_t Header;
} Index;

static void Take(void) { (void)xSemaphoreTake(Lock, portMAX_DELAY); }
static void Give(void) { (void)xSemaphoreGive(Lock); }

// With Lock.
static void CloseIndex(void)
{
    if (Index.pFile != NULL) fclose(Index.pFile);
    if (Index.pCard != NULL) (void)SDCard_Unmount(Index.pCard);
    memset(&Index, 0, sizeof(Index));
}
static bool HeaderValid(const Header_t *h)
{
    return memcmp(h->Magic, INDEX_MAGIC, sizeof(h->Magic)) == 0 && h->Games <= kMaxGames;
}
static bool OpenIndex(void)
{
    if (Index.pFile != NULL) return true;
    if (SDCard_Mount(&Index.pCard) != ESP_OK) { Index.pCard = NULL; return false; }
    Index.pFile = fopen(INDEX_PATH, "r+b");
    if (Index.pFile != NULL && ReadAt(Index.pFile, 0, &Index.Header, sizeof(Index.Header)) && HeaderValid(&Index.Header))
        return true;
    CloseIndex();
    return false;
}

// ---------------------------------------------------------------------------
// Which games someone has switched: "1234ABCD GB Name" lines, the last counts.
// ---------------------------------------------------------------------------
static esp_err_t LoadTypes(Type_t **ppTypes, size_t *pCount, uint32_t *pSignature)
{
    *ppTypes = NULL;
    *pCount = 0;
    *pSignature = 0;
    FILE *f = fopen(TYPES_PATH, "r");
    if (f == NULL) return ESP_OK;
    char Line[80];
    size_t Room = 0;
    esp_err_t Result = ESP_OK;
    bool Start = true;
    while (Result == ESP_OK && fgets(Line, sizeof(Line), f) != NULL)
    {
        const size_t n = strlen(Line);
        *pSignature = esp_rom_crc32_le(*pSignature, (const uint8_t *)Line, n);
        const bool First = Start;
        Start = n > 0 && Line[n - 1] == '\n';
        char *pEnd;
        const uint32_t Identity = (uint32_t)strtoul(Line, &pEnd, 16);
        if (!First || pEnd != Line + 8 || strncasecmp(pEnd, " GB", 3) != 0) continue;
        const bool GameBoy = Lower(pEnd[3]) != 'c';
        size_t k = 0;
        while (k < *pCount && (*ppTypes)[k].Identity != Identity) ++k;
        if (k == *pCount)
        {
            if (k == kMaxTypes) continue;
            if (k == Room)
            {
                Type_t *const p = realloc(*ppTypes, (Room += 16) * sizeof(Type_t));
                if (p == NULL) { Result = ESP_ERR_NO_MEM; continue; }
                *ppTypes = p;
            }
            ++*pCount;
        }
        (*ppTypes)[k] = (Type_t){Identity, GameBoy};
    }
    fclose(f);
    if (Result != ESP_OK) { free(*ppTypes); *ppTypes = NULL; *pCount = 0; }
    return Result;
}

static void FindInfo(const Game_t *g, GameInfo_t *pInfo)
{
    GameTable_Find(g->H.Title, FileName(g->Path), g->H.HaveCrc == 1 ? &g->H.Crc : NULL, pInfo);
}

static void FillRow(const Game_t *g, uint32_t At, const Type_t *pTypes, size_t NumTypes, Row_t *r)
{
    GameInfo_t Info;
    const char *const pName = FileName(g->Path);
    FindInfo(g, &Info);
    memset(r, 0, sizeof(*r));
    r->At = At;
    r->Maker = Info.Publisher != 0 ? Info.Publisher : Info.Developer;
    r->Known = g->H.HaveCrc;
    r->Kind = g->H.Kind;
    r->GameBoy = g->H.Kind == kGbMode_GameBoy || (Info.Notes & kGameNote_GameBoy) != 0;
    for (size_t k = 0; k < NumTypes && g->H.Kind != kGbMode_GameBoy; ++k)
        if (pTypes[k].Identity == g->H.Identity) r->GameBoy = pTypes[k].GameBoy;
    r->Genre = Info.Genre;
    r->Year = Info.Year;
    r->Players = Info.Players;
    r->Title = Info.Title;
    // Until it has been read it counts as exact: brackets don't come and go.
    if (r->Known != 0 && (Info.Notes & kGameNote_Exact) == 0) r->Flags |= kRow_Brackets;
    char Key[1];
    GameTable_SortKey(Info.Title, pName, Key, sizeof(Key));
    const uint8_t c = (uint8_t)Key[0];
    r->Letter = c < 'a' ? 0 : c;
}

// ---------------------------------------------------------------------------
// Bringing the index up to date
// ---------------------------------------------------------------------------
typedef struct { char Key[kKeySize]; Row_t Row; } Key_t;

typedef struct Builder Builder_t;
typedef esp_err_t (*OnGame_t)(Builder_t *b);
struct Builder {
    char Drive[4];
    char Rel[kBelowSize];
    char Path[kPathSize + 24];
    FF_DIR Dirs[kMaxDepth];
    uint16_t DirLength[kMaxDepth];
    FILINFO Info;
    uint64_t Signature;
    uint32_t Games;
    Header_t Header;
    FILE *pOut, *pOld;
    uint32_t At, OldAt, Misses;
    Game_t Old, New;
    Type_t *pTypes;
    size_t NumTypes;
    bool NewTable;                  // the index is from another BlueTunes
    uint8_t Rom[0x150];
};

static bool PcHasCard(void) { return PCBackupMode_GetState() == kPCBackupModeState_On; }

static esp_err_t FromFatFs(FRESULT Result)
{
    return Result == FR_OK ? ESP_OK : Result == FR_NOT_ENOUGH_CORE ? ESP_ERR_NO_MEM : ESP_FAIL;
}

// Below the mount point: "/CHROMAGIC/BACKUPS" and what is in it.
static void FatPath(Builder_t *b)
{
    snprintf(b->Path, sizeof(b->Path), "%s%s%s%s", b->Drive, ROM_BROWSER_ROOT + sizeof(SDCARD_MOUNT_POINT) - 1,
             b->Rel[0] != '\0' ? "/" : "", b->Rel);
}

// Calls OnGame for every game, folder by folder (b->Rel, b->Info).
static esp_err_t Walk(Builder_t *b, OnGame_t OnGame)
{
    int Depth = 0;
    b->Rel[0] = '\0';
    b->DirLength[0] = 0;
    b->Games = 0;
    FatPath(b);
    const FRESULT Root = f_opendir(&b->Dirs[0], b->Path);
    if (Root == FR_NO_PATH || Root == FR_NO_FILE) return ESP_OK;
    if (Root != FR_OK) return FromFatFs(Root);
    esp_err_t Result = ESP_OK;
    while (Result == ESP_OK && Depth >= 0)
    {
        const size_t Length = b->DirLength[Depth];
        b->Rel[Length] = '\0';
        Result = FromFatFs(f_readdir(&b->Dirs[Depth], &b->Info));
        if (Result != ESP_OK) break;
        const char *const pName = b->Info.fname;
        if (pName[0] == '\0') { (void)f_closedir(&b->Dirs[Depth--]); continue; }
        if (pName[0] == '.') continue;
        const bool Folder = (b->Info.fattrib & AM_DIR) != 0;
        if (!Folder && !IsRom(pName)) continue;
        const int n = snprintf(b->Rel + Length, sizeof(b->Rel) - Length, Length > 0 ? "/%s" : "%s", pName);
        if (n < 0 || Length + (size_t)n + kSavePathReserve >= sizeof(b->Rel)) continue;     // too long, as in the browser
        if (!Folder)
        {
            if (b->Games >= kMaxGames) continue;
            Result = OnGame(b);
            ++b->Games;
            continue;
        }
        if (Depth + 1 >= kMaxDepth) continue;
        FatPath(b);
        const FRESULT Opened = f_opendir(&b->Dirs[Depth + 1], b->Path);
        if (Opened == FR_NOT_ENOUGH_CORE) Result = ESP_ERR_NO_MEM;
        if (Opened != FR_OK) continue;
        b->DirLength[++Depth] = (uint16_t)(Length + (size_t)n);
    }
    while (Depth >= 0) (void)f_closedir(&b->Dirs[Depth--]);
    return Result;
}

static uint32_t FileTime(const Builder_t *b) { return (uint32_t)b->Info.fdate << 16 | b->Info.ftime; }

static esp_err_t SignGame(Builder_t *b)
{
    const uint32_t Facts[2] = {(uint32_t)b->Info.fsize, FileTime(b)};
    uint64_t h = b->Signature;
    for (const uint8_t *p = (const uint8_t *)b->Rel; *p != 0; ++p) h = (h ^ *p) * 1099511628211ull;
    for (size_t k = 0; k < sizeof(Facts); ++k) h = (h ^ ((const uint8_t *)Facts)[k]) * 1099511628211ull;
    b->Signature = h;
    return ESP_OK;
}

// The game in the index before, if the file is still the same. A game that
// was moved to the console's folder is found by the rest of its path.
static bool FindOld(Builder_t *b)
{
    if (b->pOld == NULL) return false;
    const char *const pRel = RomFolders_SkipConsole(b->Rel);
    for (int Try = 0; Try < 2; ++Try)
    {
        // Normally the next one; after a change somewhere else.
        uint32_t At = Try == 0 ? b->OldAt : sizeof(Header_t);
        const uint32_t Look = Try == 0 ? kLookAhead : b->Header.Games;
        if (fseek(b->pOld, (long)At, SEEK_SET) != 0) return false;
        for (uint32_t k = 0; k < Look && At < b->Header.Rows && ReadGame(b->pOld, &b->Old); ++k)
        {
            At += b->Old.H.Size;
            if (strcmp(RomFolders_SkipConsole(b->Old.Path), pRel) != 0) continue;
            if (b->Old.H.FileSize != (uint32_t)b->Info.fsize || b->Old.H.FileTime != FileTime(b)) continue;
            b->OldAt = At;
            b->Misses = 0;
            return true;
        }
        // Many new games: don't go through all the old ones for each.
        if (++b->Misses > 200) break;
    }
    return false;
}

static void FillKey(Key_t *k, const Game_t *g)
{
    FillRow(g, 0, NULL, 0, &k->Row);
    GameTable_SortKey(k->Row.Title, FileName(g->Path), k->Key, sizeof(k->Key));
}

// A game that has another file name now, in the index before: its title says
// where to look. Saves reading all of it again.
static bool FindRenamed(Builder_t *b)
{
    if (b->pOld == NULL || b->NewTable || b->Header.Signature == 0) return false;
    Key_t Want, Has;
    FillKey(&Want, &b->New);
    uint32_t Low = 0, High = b->Header.Games;
    Row_t r;
    while (Low < High)
    {
        const uint32_t Middle = (Low + High) / 2;
        if (!ReadAt(b->pOld, b->Header.Rows + Middle * sizeof(r), &r, sizeof(r)) || !ReadGameAt(b->pOld, r.At, &b->Old)) return false;
        FillKey(&Has, &b->Old);
        if (memcmp(Has.Key, Want.Key, kKeySize) < 0) Low = Middle + 1;
        else High = Middle;
    }
    for (int k = 0; k < 8 && Low < b->Header.Games; ++k, ++Low)
    {
        if (!ReadAt(b->pOld, b->Header.Rows + Low * sizeof(r), &r, sizeof(r)) || !ReadGameAt(b->pOld, r.At, &b->Old)) return false;
        const GameHead_t *const o = &b->Old.H, *const n = &b->New.H;
        if (o->HaveCrc != 1 || o->FileSize != n->FileSize || o->FileTime != n->FileTime || o->Identity != n->Identity) continue;
        b->New.H.Crc = o->Crc;
        b->New.H.HaveCrc = 1;
        return true;
    }
    return false;
}

static esp_err_t AddGame(Builder_t *b)
{
    Game_t *const g = &b->New;
    const bool Same = FindOld(b);
    memset(&g->H, 0, sizeof(g->H));
    if (Same) g->H = b->Old.H;
    // It could not be read the last time: another try.
    const bool Again = Same && g->H.HaveCrc == 2;
    // Our own list may say something else about the kind now: the header again.
    if (!Same || Again || b->NewTable)
    {
        snprintf(b->Path, sizeof(b->Path), "%s/%s", ROM_BROWSER_ROOT, b->Rel);
        FILE *f = fopen(b->Path, "rb");
        const bool Read = f != NULL && fread(b->Rom, sizeof(b->Rom), 1, f) == 1;
        if (f != NULL) fclose(f);
        if (Read)
        {
            memcpy(g->H.Title, b->Rom + 0x134, sizeof(g->H.Title));
            g->H.Identity = esp_rom_crc32_le((uint32_t)b->Info.fsize, b->Rom + 0x134, 0x1C);
        }
        else memset(b->Rom, 0, sizeof(b->Rom));
        g->H.Kind = Read ? GameTable_Kind(b->Rom, sizeof(b->Rom), FileName(b->Rel)) : kGbMode_Unknown;
        if (!Read) g->H.HaveCrc = 2;        // not a game: don't try to read it all
        else if (g->H.HaveCrc != 1) g->H.HaveCrc = 0;
    }
    g->H.FileSize = (uint32_t)b->Info.fsize;
    g->H.FileTime = FileTime(b);
    const size_t n = strlen(b->Rel) + 1;
    memcpy(g->Path, b->Rel, n);
    g->H.Size = (uint16_t)(sizeof(g->H) + n);
    if (!Same && g->H.HaveCrc == 0) (void)FindRenamed(b);
    if (fwrite(g, g->H.Size, 1, b->pOut) != 1) return errno == ENOSPC ? ESP_ERR_INVALID_SIZE : ESP_FAIL;
    b->At += g->H.Size;
    Done = b->Games + 1;
    return PcHasCard() ? ESP_ERR_INVALID_STATE : ESP_OK;
}

static int CompareKeys(const Key_t *a, const Key_t *b)
{
    const int d = memcmp(a->Key, b->Key, kKeySize);
    return d != 0 ? d : a->Row.At < b->Row.At ? -1 : a->Row.At > b->Row.At;
}
static int CompareForSort(const void *a, const void *b) { return CompareKeys(a, b); }

static void SiftDown(Key_t *k, size_t Count, size_t i)
{
    for (;;)
    {
        size_t Largest = i;
        for (size_t Child = 2 * i + 1; Child <= 2 * i + 2 && Child < Count; ++Child)
            if (CompareKeys(&k[Child], &k[Largest]) > 0) Largest = Child;
        if (Largest == i) return;
        const Key_t t = k[i]; k[i] = k[Largest]; k[Largest] = t;
        i = Largest;
    }
}

// The rows in alphabetical order. Little RAM: goes through the games several
// times, each time for the next few hundred rows.
static esp_err_t WriteRows(Builder_t *b)
{
    size_t Room = kMaxKeys;
    Key_t *pKeys = NULL;
    while (Room >= kMinKeys)
    {
        if (heap_caps_get_free_size(MALLOC_CAP_8BIT) >= Room * sizeof(Key_t) + kReserve &&
            (pKeys = malloc(Room * sizeof(Key_t))) != NULL) break;
        Room /= 2;
    }
    if (pKeys == NULL) return ESP_ERR_NO_MEM;
    Key_t Last = {0};
    bool HaveLast = false;
    esp_err_t Result = ESP_OK;
    for (uint32_t Written = 0; Result == ESP_OK && Written < b->Games;)
    {
        size_t Count = 0;
        uint32_t At = sizeof(Header_t);
        if (fseek(b->pOut, (long)At, SEEK_SET) != 0) Result = ESP_FAIL;
        for (uint32_t n = 0; Result == ESP_OK && n < b->Games; ++n)
        {
            if (!ReadGame(b->pOut, &b->New)) { Result = ESP_FAIL; break; }
            Key_t New = {0};
            FillRow(&b->New, At, b->pTypes, b->NumTypes, &New.Row);
            GameTable_SortKey(New.Row.Title, FileName(b->New.Path), New.Key, sizeof(New.Key));
            At += b->New.H.Size;
            if (HaveLast && CompareKeys(&New, &Last) <= 0) continue;
            if (Count == Room && CompareKeys(&New, &pKeys[0]) >= 0) continue;
            if (Count < Room)
            {
                pKeys[Count++] = New;
                if (Count == Room) for (size_t k = Room / 2; k-- > 0;) SiftDown(pKeys, Room, k);
            }
            else
            {
                pKeys[0] = New;
                SiftDown(pKeys, Room, 0);
            }
        }
        if (Result != ESP_OK || Count == 0) { Result = ESP_FAIL; break; }
        qsort(pKeys, Count, sizeof(*pKeys), CompareForSort);
        Last = pKeys[Count - 1];
        HaveLast = true;
        if (fseek(b->pOut, (long)(b->At + Written * sizeof(Row_t)), SEEK_SET) != 0) Result = ESP_FAIL;
        for (size_t k = 0; Result == ESP_OK && k < Count; ++k)
            if (fwrite(&pKeys[k].Row, sizeof(Row_t), 1, b->pOut) != 1) Result = ESP_FAIL;
        Written += Count;
        vTaskDelay(1);
    }
    free(pKeys);
    return Result;
}

static esp_err_t BuildIndex(Builder_t *b, uint64_t Signature, uint32_t Types)
{
    b->pOut = fopen(INDEX_TEMP, "w+b");
    if (b->pOut == NULL) return ESP_FAIL;
    Header_t h = {0};
    esp_err_t Result = fwrite(&h, sizeof(h), 1, b->pOut) == 1 ? ESP_OK : ESP_FAIL;
    b->At = b->OldAt = sizeof(h);
    Done = 0;
    Total = b->Games;
    if (Result == ESP_OK) Result = Walk(b, AddGame);
    if (Result == ESP_OK) Result = WriteRows(b);
    memcpy(h.Magic, INDEX_MAGIC, sizeof(h.Magic));
    h.Signature = Signature;
    h.Table = GameTable_Id();
    h.Types = Types;
    h.Games = b->Games;
    h.Rows = b->At;
    if (Result == ESP_OK && (!WriteAt(b->pOut, 0, &h, sizeof(h)) || !Sync(b->pOut))) Result = ESP_FAIL;
    if (fclose(b->pOut) != 0 && Result == ESP_OK) Result = ESP_FAIL;
    b->pOut = NULL;
    return Result;
}

static esp_err_t Update(const sdmmc_card_t *pCard)
{
    Builder_t *b = calloc(1, sizeof(Builder_t));
    if (b == NULL) return ESP_ERR_NO_MEM;
    snprintf(b->Drive, sizeof(b->Drive), "%c:", '0' + ff_diskio_get_pdrv_card(pCard));
    b->Signature = 14695981039346656037ull;
    uint32_t Types;
    esp_err_t Result = Walk(b, SignGame);
    if (Result == ESP_OK) Result = LoadTypes(&b->pTypes, &b->NumTypes, &Types);
    if (Result != ESP_OK || b->Games == 0) goto Exit;

    b->pOld = fopen(INDEX_PATH, "rb");
    if (b->pOld != NULL && (!ReadAt(b->pOld, 0, &b->Header, sizeof(b->Header)) || !HeaderValid(&b->Header)))
    {
        fclose(b->pOld);
        b->pOld = NULL;
        memset(&b->Header, 0, sizeof(b->Header));
    }
    const bool SameTable = b->pOld != NULL && b->Header.Table == GameTable_Id();
    if (SameTable && b->Header.Signature == b->Signature && b->Header.Games == b->Games && b->Header.Types == Types)
    {
        printf("GAMES up to date: %lu\n", (unsigned long)b->Games);
        goto Exit;
    }
    const uint32_t Games = b->Games;
    b->NewTable = !SameTable;
    Result = BuildIndex(b, b->Signature, Types);
    if (Result == ESP_OK && b->Games != Games) Result = ESP_ERR_INVALID_STATE;
    if (b->pOld != NULL) fclose(b->pOld);
    b->pOld = NULL;
    if (Result == ESP_OK)
    {
        Take();
        CloseIndex();
        (void)unlink(INDEX_PATH);
        if (rename(INDEX_TEMP, INDEX_PATH) != 0) Result = ESP_FAIL;
        Give();
    }
    else (void)unlink(INDEX_TEMP);
    printf("GAMES %s: %lu\n", Result == ESP_OK ? "listed" : esp_err_to_name(Result), (unsigned long)Games);
Exit:
    if (Result == ESP_OK && b->Games == 0) LastError = ESP_ERR_NOT_FOUND;
    if (b->pOld != NULL) fclose(b->pOld);
    free(b->pTypes);
    free(b);
    return Result;
}

// ---------------------------------------------------------------------------
// Reading new games as a whole
// ---------------------------------------------------------------------------
// While the list is up, or nothing runs: never while a game needs the card.
bool Games_SdGameRuns(void) { return Home_CanExitGame() && VirtualCart_IsActive(); }

static bool MayRead(void)
{
    return !PcHasCard() && !VirtualCart_IsBusy() && (ListOpen || !Home_CanExitGame()) && !Changed && !WantMove && !WantRename;
}

static bool ReadCrc(const char *pBelow, uint8_t *pBuffer, uint32_t *pCrc, uint32_t *pSize)
{
    char Path[kPathSize];
    snprintf(Path, sizeof(Path), "%s/%s", ROM_BROWSER_ROOT, pBelow);
    // Not with fread: it gets 128 bytes at a time from the card, and without a
    // buffer even single ones (this C library doesn't read straight into
    // pBuffer). A game took minutes.
    const int File = open(Path, O_RDONLY);
    if (File < 0) return false;
    uint32_t Crc = 0, Size = 0;
    int n;
    bool Ok = true;
    while ((n = (int)read(File, pBuffer, kReadSize)) > 0)
    {
        Crc = esp_rom_crc32_le(Crc, pBuffer, (uint32_t)n);
        Size += (uint32_t)n;
        if (Size % (4 * kReadSize) == 0) vTaskDelay(1);     // music and the menu come first
        if (!MayRead()) { Ok = false; break; }
    }
    if (n < 0) Ok = false;
    close(File);
    *pCrc = Crc;
    *pSize = Size;
    return Ok;
}

// With Lock. The row of a game, or false.
static bool FindRow(const char *pBelow, Game_t *g, Row_t *r, uint32_t *pRow)
{
    // The game first, then its row.
    uint32_t At = sizeof(Header_t);
    if (fseek(Index.pFile, (long)At, SEEK_SET) != 0) return false;
    for (;;)
    {
        if (At >= Index.Header.Rows || !ReadGame(Index.pFile, g)) return false;
        if (strcmp(g->Path, pBelow) == 0) break;
        At += g->H.Size;
    }
    if (fseek(Index.pFile, (long)Index.Header.Rows, SEEK_SET) != 0) return false;
    for (*pRow = 0; *pRow < Index.Header.Games; ++*pRow)
    {
        if (fread(r, sizeof(*r), 1, Index.pFile) != 1) return false;
        if (r->At == At) return true;
    }
    return false;
}

static void ReadGames(void)
{
    uint8_t *pBuffer = malloc(kReadSize);
    Game_t *g = malloc(sizeof(Game_t));
    Type_t *pTypes = NULL;
    size_t NumTypes = 0;
    uint32_t Unused, Next = 0;
    bool Ok = pBuffer != NULL && g != NULL;
    Take();
    Ok = Ok && OpenIndex() && LoadTypes(&pTypes, &NumTypes, &Unused) == ESP_OK;
    ReadTotal = ReadDone = 0;
    for (uint32_t k = 0; Ok && k < Index.Header.Games; ++k)
    {
        Row_t r;
        Ok = ReadAt(Index.pFile, Index.Header.Rows + k * sizeof(r), &r, sizeof(r));
        ++ReadTotal;
        if (Ok && r.Known != 0) ++ReadDone;
    }
    Give();
    Reading = Ok && ReadDone < ReadTotal;
    while (Ok && Reading)
    {
        if (!MayRead()) break;
        Row_t r = {0};
        uint32_t Row = 0;
        Take();
        bool Found = false;
        Ok = OpenIndex();
        if (Ok && Wanted[0] != '\0') Found = FindRow(Wanted, g, &r, &Row) && r.Known == 0;
        Wanted[0] = '\0';
        while (Ok && !Found && Next < Index.Header.Games)
        {
            Row = Next++;
            Ok = ReadAt(Index.pFile, Index.Header.Rows + Row * sizeof(r), &r, sizeof(r));
            Found = Ok && r.Known == 0;
        }
        Ok = Ok && (!Found || ReadGameAt(Index.pFile, r.At, g));
        Give();
        if (!Ok || !Found) break;

        uint32_t Size;
        const TickType_t Start = xTaskGetTickCount();
        const bool Read = ReadCrc(g->Path, pBuffer, &g->H.Crc, &Size);
        if (!Read && !MayRead()) break;
        g->H.HaveCrc = Read && Size == g->H.FileSize ? 1 : 2;     // 2: can't be read
        const uint16_t Title = r.Title;
        FillRow(g, r.At, pTypes, NumTypes, &r);
        Take();
        // Someone may have switched it meanwhile: that stays.
        Row_t Now;
        Ok = OpenIndex() && ReadAt(Index.pFile, Index.Header.Rows + Row * sizeof(r), &Now, sizeof(Now)) && Now.At == r.At;
        if (Ok && (Now.Flags & kRow_ByHand) != 0) { r.GameBoy = Now.GameBoy; r.Flags |= kRow_ByHand; }
        // It has another title now, so another place in the list: the next check
        // sorts them again (nothing has to be read again for that).
        if (Ok && r.Title != Title && Index.Header.Signature != 0)
        {
            Index.Header.Signature = 0;
            Ok = WriteAt(Index.pFile, 0, &Index.Header, sizeof(Index.Header));
            Resort = Ok;
        }
        Ok = Ok && WriteAt(Index.pFile, r.At, &g->H, sizeof(g->H)) &&
             WriteAt(Index.pFile, Index.Header.Rows + Row * sizeof(r), &r, sizeof(r)) && Sync(Index.pFile);
        Give();
        GameInfo_t Info;
        FindInfo(g, &Info);
        printf("GAMES read \"%s\" size=%lu ms=%lu crc=%08lX %s: %s\n", g->Path, (unsigned long)Size,
               (unsigned long)((xTaskGetTickCount() - Start) * portTICK_PERIOD_MS), (unsigned long)g->H.Crc,
               g->H.HaveCrc != 1 ? "FAILED" : (Info.Notes & kGameNote_Exact) != 0 ? "exact" : "not an exact copy", GameTable_Title(Info.Title));
        ++ReadDone;
        ++Changes;
    }
    Reading = false;
    free(pTypes);
    free(pBuffer);
    free(g);
}

// ---------------------------------------------------------------------------
// Moving loose games into the console's folder
// ---------------------------------------------------------------------------
const char *Games_BackupFolder(const char *pStem, const char *pExtension)
{
    static const char *const kFolder = ROM_BROWSER_ROOT "/" ROM_GB_FOLDER;
    char Path[160];
    struct stat s;
    for (int k = 0; k < 2; ++k)
    {
        const int n = snprintf(Path, sizeof(Path), "%s/%s.%s%s", ROM_BROWSER_ROOT, pStem, pExtension, k == 0 ? "" : ".old");
        if (n < 0 || n >= (int)sizeof(Path) || stat(Path, &s) == 0) return ROM_BROWSER_ROOT;
    }
    (void)mkdir(kFolder, 0775);
    return stat(kFolder, &s) == 0 && S_ISDIR(s.st_mode) ? kFolder : ROM_BROWSER_ROOT;
}

// What belongs to a game: the same name with one of these.
static const char *const kCompanions[] = {".sav", ".rtc", ".sav.old", ".rtc.old"};

static bool Exists(const char *pPath) { struct stat s; return stat(pPath, &s) == 0; }

typedef struct { char Name[256]; char From[kPathSize + 8], To[kPathSize + 8]; FF_DIR Dir; FILINFO Info; } Mover_t;

static bool MakePaths(Mover_t *m, const char *pStem, int StemLength, const char *pExtension)
{
    const int a = snprintf(m->From, sizeof(m->From), "%s/%.*s%s", ROM_BROWSER_ROOT, StemLength, pStem, pExtension);
    const int b = snprintf(m->To, sizeof(m->To), "%s/%.*s%s", CONSOLE_PATH, StemLength, pStem, pExtension);
    return a > 0 && b > 0 && a < (int)sizeof(m->From) && b + kSavePathReserve < kPathSize;
}

static bool Companion(char *pOut, const char *pRom, size_t k)
{
    const int Stem = (int)(strrchr(pRom, '.') - pRom);
    const int n = snprintf(pOut, kPathSize + 8, "%.*s%s", Stem, pRom, kCompanions[k]);
    return n > 0 && n < kPathSize + 8;
}

// m->From, m->To: the game's file. Saves first, the game last. Anything that
// has been renamed already is left alone.
static bool RenameFiles(Mover_t *m, char *pFrom, char *pTo)
{
    for (size_t k = 0; k < sizeof(kCompanions) / sizeof(kCompanions[0]); ++k)
        if (!Companion(pFrom, m->From, k) || !Companion(pTo, m->To, k) ||
            (Exists(pFrom) && !Exists(pTo) && rename(pFrom, pTo) != 0)) return false;
    if (Exists(m->From) && (Exists(m->To) || rename(m->From, m->To) != 0)) return false;
    // It keeps its GB mode. The old name stays listed: taking it out writes the
    // whole list anew, and a power failure would lose all of it.
    const char *const pOld = RomFolders_ListName(m->From), *const pNew = RomFolders_ListName(m->To);
    if (pOld != NULL && pNew != NULL && strcasecmp(pOld, pNew) != 0 && GbMode_IsOn(GB_MODE_LIST, pOld))
        return GbMode_Set(GB_MODE_LIST, pNew, true);
    return true;
}

// The game that was being renamed when the power went.
static void FinishRenaming(void)
{
    if (!Exists(RENAMING_PATH)) return;
    Mover_t *m = malloc(sizeof(Mover_t));
    char *p = malloc(2 * (kPathSize + 8));
    if (m != NULL && p != NULL)
    {
        FILE *f = fopen(RENAMING_PATH, "rb");
        // Only if all of it was written: nothing has been renamed before.
        const bool Whole = f != NULL && fread(m->From, sizeof(m->From), 1, f) == 1 && fread(m->To, sizeof(m->To), 1, f) == 1 &&
                           fread(m->Name, 4, 1, f) == 1 && memcmp(m->Name, "END", 4) == 0;
        if (f != NULL) fclose(f);
        if (!Whole || RenameFiles(m, p, p + kPathSize + 8) || Exists(m->To)) (void)unlink(RENAMING_PATH);
        Checked = false;
    }
    free(p);
    free(m);
}

static bool RenameGame(Mover_t *m)
{
    char *p = malloc(2 * (kPathSize + 8));
    if (p == NULL) return false;
    char *const pFrom = p, *const pTo = p + kPathSize + 8;
    bool Ok = !Exists(m->To);
    // A save lying there already may be another game's.
    for (size_t k = 0; Ok && k < sizeof(kCompanions) / sizeof(kCompanions[0]); ++k)
        Ok = Companion(pFrom, m->From, k) && Companion(pTo, m->To, k) && !Exists(pTo);
    if (Ok)
    {
        FILE *f = fopen(RENAMING_PATH, "wb");
        Ok = f != NULL && fwrite(m->From, sizeof(m->From), 1, f) == 1 && fwrite(m->To, sizeof(m->To), 1, f) == 1 &&
             fwrite("END", 4, 1, f) == 1 && Sync(f);
        if (f != NULL && fclose(f) != 0) Ok = false;
        if (Ok) Ok = RenameFiles(m, pFrom, pTo);
        else (void)unlink(RENAMING_PATH);
        if (Ok) (void)unlink(RENAMING_PATH);
    }
    free(p);
    return Ok;
}

// Saves first, the game last: if the power goes, the rest moves next time.
static bool MoveGame(Mover_t *m)
{
    const char *pDot = strrchr(m->Name, '.');
    const int Stem = (int)(pDot - m->Name);
    if (!MakePaths(m, m->Name, Stem, pDot) || Exists(m->To)) return false;
    for (size_t k = 0; k < sizeof(kCompanions) / sizeof(kCompanions[0]); ++k)
        if (!MakePaths(m, m->Name, Stem, kCompanions[k]) || (Exists(m->From) && Exists(m->To))) return false;
    (void)MakePaths(m, m->Name, Stem, pDot);
    return RenameGame(m);
}

// The next thing to move after Skip others. Folders count: they hold games.
// pCount: how many there are in all, instead.
static bool NextLoose(Mover_t *m, const sdmmc_card_t *pCard, uint32_t Skip, uint32_t *pCount)
{
    char Path[sizeof(ROM_BROWSER_ROOT) + 4];
    snprintf(Path, sizeof(Path), "%c:%s", '0' + ff_diskio_get_pdrv_card(pCard), ROM_BROWSER_ROOT + sizeof(SDCARD_MOUNT_POINT) - 1);
    if (f_opendir(&m->Dir, Path) != FR_OK) return false;
    bool Found = false;
    while (!Found && f_readdir(&m->Dir, &m->Info) == FR_OK && m->Info.fname[0] != '\0')
    {
        const char *const p = m->Info.fname;
        const bool Folder = (m->Info.fattrib & AM_DIR) != 0;
        if (p[0] == '.' || (Folder ? strcasecmp(p, ROM_GB_FOLDER) == 0 : !IsRom(p))) continue;
        if (pCount != NULL) { ++*pCount; continue; }
        if (Skip > 0) { --Skip; continue; }
        snprintf(m->Name, sizeof(m->Name), "%s", p);
        Found = true;
    }
    (void)f_closedir(&m->Dir);
    return Found;
}

bool Games_CanMove(void)
{
    sdmmc_card_t *pCard = NULL;
    if (SDCard_Mount(&pCard) != ESP_OK) return false;
    Mover_t *m = malloc(sizeof(Mover_t));
    const bool Can = m != NULL && NextLoose(m, pCard, 0, NULL);
    free(m);
    (void)SDCard_Unmount(pCard);
    return Can;
}

// All of BACKUPS becomes the console's folder: three quick steps, however many
// games there are. If the power goes in between, this finishes it.
static bool FinishMovingAll(void)
{
    if (!Exists(MOVING_PATH)) return false;
    (void)mkdir(ROM_BROWSER_ROOT, 0777);
    return !Exists(CONSOLE_PATH) && rename(MOVING_PATH, CONSOLE_PATH) == 0;
}

static esp_err_t MoveGames(const sdmmc_card_t *pCard)
{
    Mover_t *m = malloc(sizeof(Mover_t));
    if (m == NULL) return ESP_ERR_NO_MEM;
    esp_err_t Result = ESP_OK;
    uint32_t Count = 0;
    Done = 0;
    (void)NextLoose(m, pCard, 0, &Count);
    Total = Count;
    if (Games_SdGameRuns() || VirtualCart_IsBusy()) Result = ESP_ERR_INVALID_STATE;
    else if (!Exists(CONSOLE_PATH) && !Exists(MOVING_PATH) && rename(ROM_BROWSER_ROOT, MOVING_PATH) == 0)
    {
        // Couldn't it finish? Then everything back to where it was.
        if (FinishMovingAll()) Moved = Count;
        else
        {
            (void)rmdir(ROM_BROWSER_ROOT);
            (void)rename(MOVING_PATH, ROM_BROWSER_ROOT);
            Result = ESP_FAIL;
        }
        goto Exit;
    }
    // Some are there already: one by one.
    if (Result == ESP_OK && mkdir(CONSOLE_PATH, 0777) != 0 && errno != EEXIST) Result = ESP_FAIL;
    while (Result == ESP_OK && NextLoose(m, pCard, Left, NULL))
    {
        if (PcHasCard() || Games_SdGameRuns() || VirtualCart_IsBusy()) { Result = ESP_ERR_INVALID_STATE; break; }
        bool Ok;
        if ((m->Info.fattrib & AM_DIR) != 0)
            Ok = MakePaths(m, m->Name, (int)strlen(m->Name), "") && !Exists(m->To) && rename(m->From, m->To) == 0;
        else Ok = MoveGame(m);
        if (Ok) ++Moved;
        else ++Left;
        ++Done;
    }
Exit:
    free(m);
    printf("GAMES moved %lu, left %lu: %s\n", (unsigned long)Moved, (unsigned long)Left, esp_err_to_name(Result));
    return Result;
}

// ---------------------------------------------------------------------------
// Renaming files to their game's title
// ---------------------------------------------------------------------------
// The file name a game should have, if it is an exact copy and has another.
static bool BetterName(const Game_t *g, bool Twin, char *pName, size_t Size)
{
    if (g->H.HaveCrc != 1) return false;
    const char *const pNow = FileName(g->Path);
    GameInfo_t Info;
    GameTable_Find(g->H.Title, pNow, &g->H.Crc, &Info);
    if ((Info.Notes & kGameNote_Exact) == 0) return false;
    // It had a twin once: that name is good as well, no need to ask again.
    if (!Twin && GameTable_FileName(Info.Title, Info.Release, true, pNow, pName, Size) && strcasecmp(pName, pNow) == 0) return false;
    return GameTable_FileName(Info.Title, Info.Release, Twin, pNow, pName, Size) && strcasecmp(pName, pNow) != 0;
}

// With the index as it is. m NULL: only counts.
static esp_err_t RenameGames(Mover_t *m)
{
    Game_t *g = malloc(sizeof(Game_t));
    if (g == NULL) return ESP_ERR_NO_MEM;
    char Name[256];
    uint32_t Count = 0, Which = 0;
    uint16_t Before = 0;
    esp_err_t Result = ESP_OK;
    Take();
    if (!OpenIndex()) Result = ESP_FAIL;
    const uint32_t Games = Result == ESP_OK ? Index.Header.Games : 0;
    Give();
    if (m != NULL) Total = Games;
    for (uint32_t Row = 0; Result == ESP_OK && Row < Games; ++Row)
    {
        if (m != NULL ? PcHasCard() || Games_SdGameRuns() || VirtualCart_IsBusy() : !MayRead()) { Result = ESP_ERR_INVALID_STATE; break; }
        Row_t r, After = {0};
        Take();
        bool Ok = OpenIndex() && ReadAt(Index.pFile, Index.Header.Rows + Row * sizeof(r), &r, sizeof(r)) &&
                  (Row + 1 == Games || fread(&After, sizeof(After), 1, Index.pFile) == 1) && ReadGameAt(Index.pFile, r.At, g);
        Give();
        if (!Ok) { Result = ESP_FAIL; break; }
        const bool Twin = r.Title != 0 && (r.Title == Before || r.Title == After.Title);
        Before = r.Title;
        if (m != NULL) Done = Row + 1;
        if (!BetterName(g, Twin, Name, sizeof(Name))) continue;
        ++Count;
        Which += g->H.Identity ^ g->H.Crc;
        if (m == NULL) continue;
        const int Folder = (int)(FileName(g->Path) - g->Path);
        const int a = snprintf(m->From, sizeof(m->From), "%s/%s", ROM_BROWSER_ROOT, g->Path);
        const int b = snprintf(m->To, sizeof(m->To), "%s/%.*s%s", ROM_BROWSER_ROOT, Folder, g->Path, Name);
        Ok = a > 0 && b > 0 && a < (int)sizeof(m->From) && b + kSavePathReserve < kPathSize && RenameGame(m);
        if (Ok) ++Moved;
        else ++Left;
    }
    if (m == NULL && Result == ESP_OK) { Renames = Count; RenamesWhich = Which; RenamesKnown = true; }
    free(g);
    if (m != NULL) printf("GAMES renamed %lu, left %lu: %s\n", (unsigned long)Moved, (unsigned long)Left, esp_err_to_name(Result));
    return Result;
}

bool Games_CanRename(uint32_t *pGames, uint32_t *pWhich)
{
    const bool Known = RenamesKnown && State == kGames_Ready;
    *pGames = Known ? Renames : 0;
    *pWhich = Known ? RenamesWhich : 0;
    return Known;
}

void Games_MoveResult(uint32_t *pMoved, uint32_t *pLeft) { *pMoved = Moved; *pLeft = Left; }

// ---------------------------------------------------------------------------
// The task
// ---------------------------------------------------------------------------
static void UpdateTask(void *pArg)
{
    (void)pArg;
    bool Again;
    do
    {
        sdmmc_card_t *pCard = NULL;
        esp_err_t Result = SDCard_Mount(&pCard);
        if (Result == ESP_OK)
        {
            if (FinishMovingAll()) Checked = false;
            FinishRenaming();
            if (WantMove)
            {
                State = kGames_Moving;
                Moved = Left = 0;
                Take();
                CloseIndex();
                Give();
                (void)MoveGames(pCard);
                WantMove = false;
                Checked = false;
            }
            if (WantRename)
            {
                State = kGames_Renaming;
                Moved = Left = 0;
                Mover_t *m = malloc(sizeof(Mover_t));
                if (m != NULL) (void)RenameGames(m);
                free(m);
                WantRename = false;
                Checked = false;
            }
            if (!Checked)
            {
                RenamesKnown = false;
                State = kGames_Checking;
                LastError = ESP_OK;
                portENTER_CRITICAL(&StateLock);
                Changed = false;
                portEXIT_CRITICAL(&StateLock);
                Result = Update(pCard);
                const bool Empty = Result == ESP_OK && LastError == ESP_ERR_NOT_FOUND;
                LastError = Result;
                Checked = Result == ESP_OK;
                ++Changes;
                ++Listings;
                State = Result != ESP_OK ? kGames_Failed : Empty ? kGames_Empty : kGames_Ready;
            }
            if (State == kGames_Ready)
            {
                const uint32_t Before = Changes;
                ReadGames();
                // In order again, while the list stays as it is until then.
                if (Resort && MayRead() && Update(pCard) != ESP_OK && !Exists(INDEX_PATH))
                {
                    Checked = false;
                    LastError = Result = ESP_FAIL;
                    State = kGames_Failed;
                }
                Resort = false;
                if (State == kGames_Ready && !RenamesKnown && MayRead()) (void)RenameGames(NULL);
                if (Changes != Before) ++Listings;
            }
            (void)SDCard_Unmount(pCard);
        }
        else
        {
            WantMove = WantRename = false;
            LastError = Result;
            State = kGames_Failed;
        }
        portENTER_CRITICAL(&StateLock);
        if (Changed) Checked = false;
        Again = (Changed || WantMove || WantRename) && Result == ESP_OK && !PcHasCard();
        Changed = false;
        if (!Again) Running = false;
        portEXIT_CRITICAL(&StateLock);
    } while (Again);
    if (!ListOpen)
    {
        Take();
        CloseIndex();
        Give();
    }
    vTaskDelete(NULL);
}

static void StartTask(void)
{
    portENTER_CRITICAL(&StateLock);
    const bool Start = !Running;
    Running = true;
    portEXIT_CRITICAL(&StateLock);
    if (!Start) return;
    if (xTaskCreate(UpdateTask, "games", kTaskStack, NULL, kTaskPriority, NULL) == pdPASS) return;
    LastError = ESP_ERR_NO_MEM;
    if (!Checked) State = kGames_Failed;
    WantMove = false;
    Running = false;
}

static void Initialize(void)
{
    if (Lock == NULL) Lock = xSemaphoreCreateMutexStatic(&LockStorage);
}

void Games_Open(void)
{
    Initialize();
    ListOpen = true;
    if (!Checked && !Running) State = kGames_Checking;
    // New games may still have to be read, too.
    if (!Checked || State == kGames_Ready) StartTask();
}

void Games_Move(void)
{
    Initialize();
    WantMove = true;
    State = kGames_Moving;
    Done = Total = 0;
    StartTask();
}

void Games_Rename(void)
{
    Initialize();
    WantRename = true;
    State = kGames_Renaming;
    Done = Total = 0;
    StartTask();
}

void Games_Invalidate(void)
{
    portENTER_CRITICAL(&StateLock);
    if (Running) Changed = true;
    else Checked = false;
    portEXIT_CRITICAL(&StateLock);
}

GamesState_t Games_GetState(uint32_t *pDone, uint32_t *pTotal, esp_err_t *pError)
{
    *pDone = Done;
    *pTotal = Total;
    *pError = LastError;
    return State;
}

bool Games_IsReading(uint32_t *pDone, uint32_t *pTotal)
{
    *pDone = ReadDone;
    *pTotal = ReadTotal;
    return Reading;
}

uint32_t Games_Changes(void) { return Changes; }
uint32_t Games_Listings(void) { return Listings; }

// ---------------------------------------------------------------------------
// The lists
// ---------------------------------------------------------------------------
static struct {
    GamesView_t View;
    int Group;
    size_t Count;
    uint16_t Marks[kMaxGames / kMarkStep + 1];  // every kMarkStep-th game's row in the index
    uint16_t *pGroups;                          // games in each group
    int NumGroups;
} List;

static int GroupOf(GamesView_t View, const Row_t *r)
{
    switch (View)
    {
        case kGamesView_Makers:  return r->Maker;
        case kGamesView_Genres:  return r->Genre;
        case kGamesView_Years:   return r->Year;
        case kGamesView_Players: return r->Players;
        default: return kGames_NoGroup;
    }
}

static bool Matches(const Row_t *r)
{
    switch (List.View)
    {
        case kGamesView_All:       return true;
        case kGamesView_GameBoy:   return r->GameBoy != 0;
        case kGamesView_Color:     return r->GameBoy == 0 && r->Kind != kGbMode_Unknown;
        case kGamesView_Dual:      return r->Kind == kGbMode_Dual;
        case kGamesView_ColorOnly: return r->Kind == kGbMode_ColorOnly;
        default: return List.Group == kGames_NoGroup || GroupOf(List.View, r) == List.Group;
    }
}

// Calls OnRow for the index's rows from First on until it returns false.
typedef bool (*OnRow_t)(uint32_t Row, const Row_t *r, void *pArg);
static bool EachRow(uint32_t First, OnRow_t OnRow, void *pArg)
{
    Row_t Rows[kRowBuffer];
    if (fseek(Index.pFile, (long)(Index.Header.Rows + First * sizeof(Row_t)), SEEK_SET) != 0) return false;
    while (First < Index.Header.Games)
    {
        const uint32_t n = Index.Header.Games - First < kRowBuffer ? Index.Header.Games - First : kRowBuffer;
        if (fread(Rows, sizeof(Row_t), n, Index.pFile) != n) return false;
        for (uint32_t k = 0; k < n; ++k) if (!OnRow(First + k, &Rows[k], pArg)) return true;
        First += n;
    }
    return true;
}

static bool CountRow(uint32_t Row, const Row_t *r, void *pArg)
{
    (void)pArg;
    if (List.pGroups != NULL)
    {
        const int g = GroupOf(List.View, r);
        if (g >= 0 && g < List.NumGroups && ++List.pGroups[g] == 1) ++List.Count;
        return true;
    }
    if (!Matches(r)) return true;
    if (List.Count % kMarkStep == 0) List.Marks[List.Count / kMarkStep] = (uint16_t)Row;
    ++List.Count;
    return true;
}

static void ForgetList(void)
{
    free(List.pGroups);
    List.pGroups = NULL;
    List.Count = 0;
}

esp_err_t Games_SetList(GamesView_t View, int Group, size_t *pCount)
{
    *pCount = 0;
    ForgetList();
    if (State != kGames_Ready) return ESP_ERR_INVALID_STATE;
    List.View = View;
    List.Group = Group;
    if (View >= kGamesView_Makers && Group == kGames_NoGroup)
    {
        List.NumGroups = View == kGamesView_Makers ? GameTable_NumMakers() + 1 : 256;
        List.pGroups = calloc((size_t)List.NumGroups, sizeof(uint16_t));
        if (List.pGroups == NULL) return ESP_ERR_NO_MEM;
    }
    Take();
    const bool Ok = OpenIndex() && EachRow(0, CountRow, NULL);
    Give();
    if (!Ok) { ForgetList(); return ESP_FAIL; }
    *pCount = List.Count;
    return ESP_OK;
}

typedef struct { size_t Skip; Row_t Row; bool Found, Twin; uint16_t Before; } Find_t;
static bool FindNth(uint32_t Row, const Row_t *r, void *pArg)
{
    (void)Row;
    Find_t *const f = pArg;
    if (!Matches(r)) return true;
    if (f->Found)                   // the one after it
    {
        f->Twin = f->Twin || (r->Title != 0 && r->Title == f->Row.Title);
        return false;
    }
    if (f->Skip-- > 0) { f->Before = r->Title; return true; }
    f->Row = *r;
    f->Twin = r->Title != 0 && r->Title == f->Before;
    f->Found = true;
    return true;
}

bool Games_At(size_t Row, char *pPath, size_t Size, char *pName, size_t NameSize, uint32_t *pKey)
{
    pPath[0] = pName[0] = '\0';
    *pKey = 0;
    if (List.pGroups != NULL || Row >= List.Count) return false;
    // From the game before it on, which may have the same title.
    size_t Mark = Row / kMarkStep;
    if (Mark > 0 && Row % kMarkStep == 0) --Mark;
    Find_t f = {.Skip = Row - Mark * kMarkStep};
    Game_t *g = malloc(sizeof(Game_t));
    if (g == NULL) return false;
    Take();
    const bool Ok = OpenIndex() && EachRow(List.Marks[Mark], FindNth, &f) && f.Found && ReadGameAt(Index.pFile, f.Row.At, g);
    Give();
    if (Ok)
    {
        snprintf(pPath, Size, "%s", g->Path);
        GameInfo_t Info;
        FindInfo(g, &Info);
        GameTable_ShownName(f.Row.Title, Info.Release, (f.Row.Flags & kRow_Brackets) != 0, f.Twin, FileName(g->Path), pName, NameSize);
        *pKey = f.Row.At;
    }
    free(g);
    return Ok;
}

typedef struct { uint32_t Key; size_t n; bool Found; } FindKey_t;
static bool FindKey(uint32_t Row, const Row_t *r, void *pArg)
{
    (void)Row;
    FindKey_t *const f = pArg;
    if (!Matches(r)) return true;
    f->Found = r->At == f->Key;
    if (!f->Found) ++f->n;
    return !f->Found;
}

size_t Games_RowOf(uint32_t Key, size_t Otherwise)
{
    FindKey_t f = {.Key = Key};
    if (List.pGroups != NULL || List.Count == 0) return 0;
    Take();
    const bool Ok = OpenIndex() && EachRow(0, FindKey, &f);
    Give();
    return Ok && f.Found && f.n < List.Count ? f.n : Otherwise < List.Count ? Otherwise : List.Count - 1;
}

void Games_EachTitle(void (*OnTitle)(const char *pPath, uint16_t Title, uint16_t Release, bool Brackets, void *pArg), void *pArg)
{
    if (State != kGames_Ready) return;
    Game_t *g = malloc(sizeof(Game_t));
    if (g == NULL) return;
    Take();
    bool Ok = OpenIndex() && fseek(Index.pFile, (long)sizeof(Header_t), SEEK_SET) == 0;
    for (uint32_t k = 0; Ok && k < Index.Header.Games; ++k)
    {
        GameInfo_t Info;
        Ok = ReadGame(Index.pFile, g);
        if (!Ok) break;
        FindInfo(g, &Info);
        OnTitle(g->Path, Info.Title, Info.Release, g->H.HaveCrc != 0 && (Info.Notes & kGameNote_Exact) == 0, pArg);
    }
    Give();
    free(g);
}

// Groups in order, the games that nothing is known about (0) last. Years: the
// newest last, like the music's.
bool Games_GroupAt(size_t Row, int *pGroup, uint32_t *pGames)
{
    if (List.pGroups == NULL || Row >= List.Count) return false;
    int g = 0;
    for (size_t n = 0; g < List.NumGroups; )
    {
        if (++g == List.NumGroups) { g = 0; break; }
        if (List.pGroups[g] != 0 && n++ == Row) break;
    }
    *pGroup = g;
    *pGames = List.pGroups[g];
    return true;
}

size_t Games_IndexOf(int Group)
{
    int g;
    uint32_t n;
    for (size_t k = 0; k < List.Count; ++k)
        if (Games_GroupAt(k, &g, &n) && g == Group) return k;
    return 0;
}

typedef struct { size_t n, Index; bool Forward; uint8_t Letter, Current; size_t Start, Before; size_t Result; bool Found; } Jump_t;

// Row n has this letter. false: done.
static bool JumpStep(Jump_t *j, uint8_t Letter)
{
    if (j->n == 0 || Letter != j->Letter)
    {
        j->Before = j->Start;
        j->Start = j->n;
        j->Letter = Letter;
        if (j->n > j->Index)
        {
            j->Result = j->n;
            j->Found = true;
            return false;
        }
    }
    if (j->n == j->Index && !j->Forward)
    {
        j->Result = j->Start < j->Index ? j->Start : j->Before;
        j->Found = true;
        return false;
    }
    ++j->n;
    return true;
}
static bool JumpRow(uint32_t Row, const Row_t *r, void *pArg)
{
    (void)Row;
    return !Matches(r) || JumpStep(pArg, r->Letter);
}

size_t Games_Jump(size_t Row, bool Forward)
{
    if (List.Count == 0 || Row >= List.Count) return 0;
    Jump_t j = {.Index = Row, .Forward = Forward};
    if (List.pGroups != NULL && List.View != kGamesView_Makers)
        return Forward ? (Row + 4 < List.Count ? Row + 4 : List.Count - 1) : (Row > 4 ? Row - 4 : 0);
    if (List.pGroups != NULL)
    {
        for (int g = 1; g < List.NumGroups; ++g)
        {
            const uint8_t c = Lower(GameTable_Maker((uint16_t)g)[0]);
            if (List.pGroups[g] != 0 && !JumpStep(&j, c < 'a' ? 0 : c)) return j.Result;
        }
        return j.Found ? j.Result : List.Count - 1;         // "Unknown", or the end
    }
    Take();
    const bool Ok = OpenIndex() && EachRow(0, JumpRow, &j);
    Give();
    return !Ok ? Row : j.Found ? j.Result : List.Count - 1;
}

void Games_Close(void)
{
    ListOpen = false;
    ForgetList();
    if (Lock == NULL || Running) return;        // the task closes it
    Take();
    CloseIndex();
    Give();
}

// ---------------------------------------------------------------------------
// One game
// ---------------------------------------------------------------------------
esp_err_t Games_Details(const char *pBelow, GameDetails_t *d)
{
    memset(d, 0, sizeof(*d));
    d->pGenre = "";
    d->Kind = kGbMode_Unknown;
    d->Pending = true;
    if (State == kGames_Failed) return LastError;
    if (State != kGames_Ready) return ESP_OK;
    Game_t *g = malloc(sizeof(Game_t));
    if (g == NULL) return ESP_ERR_NO_MEM;
    Row_t r;
    uint32_t Row;
    Take();
    const bool Ok = OpenIndex() && FindRow(pBelow, g, &r, &Row);
    if (Ok && r.Known == 0) snprintf(Wanted, sizeof(Wanted), "%s", pBelow);
    Give();
    if (Ok)
    {
        GameInfo_t Info;
        FindInfo(g, &Info);
        GameTable_Release(Info.Release, d->Release, sizeof(d->Release));
        snprintf(d->Title, sizeof(d->Title), "%s", GameTable_Title(Info.Title));
        snprintf(d->Developer, sizeof(d->Developer), "%s", GameTable_Maker(Info.Developer));
        snprintf(d->Publisher, sizeof(d->Publisher), "%s", GameTable_Maker(Info.Publisher));
        d->pGenre = GameTable_Genre(Info.Genre);
        d->Year = Info.Year != 0 ? (uint16_t)(1970 + Info.Year) : 0;
        d->Month = Info.Month;
        d->Day = Info.Day;
        d->Players = Info.Players;
        d->Chromatic = (Info.Notes & kGameNote_Chromatic) != 0;
        d->Kind = (GbModeKind_t)r.Kind;
        d->GameBoy = r.GameBoy != 0;
        d->Pending = r.Known == 0;
        if (d->Pending && !Running) StartTask();
    }
    free(g);
    return Ok ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t Games_SetGameBoy(const char *pBelow, bool GameBoy)
{
    if (State != kGames_Ready) return ESP_ERR_INVALID_STATE;
    Game_t *g = malloc(sizeof(Game_t));
    if (g == NULL) return ESP_ERR_NO_MEM;
    Row_t r;
    uint32_t Row;
    esp_err_t Result = ESP_FAIL;
    Take();
    if (OpenIndex() && FindRow(pBelow, g, &r, &Row) && (r.Kind == kGbMode_Dual || r.Kind == kGbMode_ColorOnly))
    {
        FILE *f = fopen(TYPES_PATH, "a");
        bool Ok = f != NULL && fprintf(f, "%08lX %s %.60s\n", (unsigned long)g->H.Identity, GameBoy ? "GB" : "GBC", FileName(pBelow)) > 0;
        if (f != NULL && fclose(f) != 0) Ok = false;
        r.GameBoy = GameBoy;
        r.Flags |= kRow_ByHand;
        if (Ok && WriteAt(Index.pFile, Index.Header.Rows + Row * sizeof(r), &r, sizeof(r)) && Sync(Index.pFile)) Result = ESP_OK;
    }
    // The same game can be on the card twice: the next check lists the other
    // one right as well (GAMETYPE.TXT has changed).
    Give();
    free(g);
    if (Result == ESP_OK) ++Changes;
    return Result;
}
