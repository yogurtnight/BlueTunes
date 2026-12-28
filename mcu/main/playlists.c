#include "playlists.h"

#include "sd_card.h"

#include "esp_console.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    kPathSize = 320,
    kLineSize = 400,
    kFileNameSize = 96,             // names made on the Chromatic
    kAnyNameSize = 256,             // names made on a computer (any characters, UTF-8)
};

typedef struct {
    char *File;                     // file name in PLAYLISTS, with extension
    uint16_t Songs;
} Info_t;

void Playlists_Close(void);

static Info_t *List;
static size_t ListCount;

static void FreeList(void)
{
    for (size_t k = 0; k < ListCount; ++k) free(List[k].File);
    free(List);
    List = NULL;
    ListCount = 0;
}

static char **Songs;                // the open playlist
static size_t SongCount;
static size_t OpenIndex = SIZE_MAX;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
static bool HasExtension(const char *pName, const char *pExt)
{
    const char *pDot = strrchr(pName, '.');
    return pDot != NULL && strcasecmp(pDot, pExt) == 0;
}

static bool IsPlaylistFile(const char *pName)
{
    return pName[0] != '.' && (HasExtension(pName, ".m3u8") || HasExtension(pName, ".m3u"));
}

static void FreeSongs(char **ppSongs, size_t Count)
{
    if (ppSongs == NULL) return;
    for (size_t k = 0; k < Count; ++k) free(ppSongs[k]);
    free(ppSongs);
}

static esp_err_t Mount(sdmmc_card_t **ppCard)
{
    return SDCard_Mount(ppCard);
}

static esp_err_t Unmount(sdmmc_card_t *pCard, esp_err_t Result)
{
    const esp_err_t Unmounted = SDCard_Unmount(pCard);
    return Result == ESP_OK ? Unmounted : Result;
}

static bool PathFor(const char *pFile, char *pOut, size_t OutSize)
{
    const int n = snprintf(pOut, OutSize, "%s/%s", PLAYLISTS_DIR, pFile);
    return n > 0 && (size_t)n < OutSize;
}

bool Playlists_NormalizeLine(const char *pLine, char *pOut, size_t OutSize)
{
    if (pLine == NULL || pOut == NULL || OutSize == 0) return false;

    // Trim (and drop a UTF-8 byte order mark).
    if ((unsigned char)pLine[0] == 0xEF && (unsigned char)pLine[1] == 0xBB && (unsigned char)pLine[2] == 0xBF)
        pLine += 3;
    while (*pLine == ' ' || *pLine == '\t') ++pLine;
    char Line[kLineSize];
    snprintf(Line, sizeof(Line), "%s", pLine);
    size_t Length = strlen(Line);
    while (Length > 0 && (Line[Length - 1] == '\r' || Line[Length - 1] == '\n' ||
                          Line[Length - 1] == ' ' || Line[Length - 1] == '\t'))
        Line[--Length] = '\0';
    if (Length == 0 || Line[0] == '#') return false;
    if (strncasecmp(Line, "http:", 5) == 0 || strncasecmp(Line, "https:", 6) == 0) return false;
    for (char *p = Line; *p; ++p)
        if (*p == '\\') *p = '/';

    // Where the path starts from.
    const char *pPath = Line;
    char Joined[kLineSize + 16];
    if (strncasecmp(pPath, "file:///", 8) == 0) pPath += 7;                 // "/E:/MUSIC/..." or "/sdcard/..."
    if (pPath[0] == '/' && isalpha((unsigned char)pPath[1]) && pPath[2] == ':') ++pPath;
    if (isalpha((unsigned char)pPath[0]) && pPath[1] == ':') pPath += 2;     // drive letter: card root
    if (strncmp(pPath, "/sdcard/", 8) == 0) pPath += 7;
    if (pPath[0] == '/')
        snprintf(Joined, sizeof(Joined), "%s", pPath + 1);                   // from the card's root
    else
        snprintf(Joined, sizeof(Joined), "PLAYLISTS/%s", pPath);             // next to the playlist

    // Resolve "." and ".." segments.
    size_t Out = 0;
    char *pSave = NULL;
    for (char *pSeg = strtok_r(Joined, "/", &pSave); pSeg != NULL; pSeg = strtok_r(NULL, "/", &pSave))
    {
        if (strcmp(pSeg, ".") == 0) continue;
        if (strcmp(pSeg, "..") == 0)
        {
            if (Out == 0) return false;                     // above the card's root
            while (Out > 0 && pOut[Out - 1] != '/') --Out;
            if (Out > 0) --Out;                             // the '/' before it
            pOut[Out] = '\0';
            continue;
        }
        const size_t SegLength = strlen(pSeg);
        if (Out + (Out > 0 ? 1 : 0) + SegLength + 1 > OutSize) return false;
        if (Out > 0) pOut[Out++] = '/';
        memcpy(pOut + Out, pSeg, SegLength);
        Out += SegLength;
        pOut[Out] = '\0';
    }
    return Out > 0 && HasExtension(pOut, ".mp3");
}

// Reads a playlist file into a list of paths from the card's root. With
// ppSongs NULL it only counts. The card must be mounted.
static esp_err_t ReadFile(const char *pFile, char ***pppSongs, size_t *pCount)
{
    *pCount = 0;
    if (pppSongs != NULL) *pppSongs = NULL;
    char Path[kPathSize];
    if (!PathFor(pFile, Path, sizeof(Path))) return ESP_ERR_INVALID_SIZE;
    FILE *pIn = fopen(Path, "r");
    if (pIn == NULL) return ESP_FAIL;

    char **ppSongs = NULL;
    if (pppSongs != NULL)
    {
        ppSongs = calloc(kPlaylists_MaxSongs, sizeof(char *));
        if (ppSongs == NULL)
        {
            fclose(pIn);
            return ESP_ERR_NO_MEM;
        }
    }
    esp_err_t Result = ESP_OK;
    size_t Count = 0;
    char Line[kLineSize], Song[kPathSize];
    while (Count < kPlaylists_MaxSongs && fgets(Line, sizeof(Line), pIn) != NULL)
    {
        const size_t Length = strlen(Line);
        if (Length > 0 && Line[Length - 1] != '\n' && !feof(pIn))
        {
            // Line too long for us: skip the rest of it.
            int c;
            while ((c = fgetc(pIn)) != EOF && c != '\n') {}
            continue;
        }
        if (!Playlists_NormalizeLine(Line, Song, sizeof(Song))) continue;
        if (ppSongs != NULL)
        {
            ppSongs[Count] = strdup(Song);
            if (ppSongs[Count] == NULL)
            {
                Result = ESP_ERR_NO_MEM;
                break;
            }
        }
        ++Count;
    }
    fclose(pIn);
    if (Result != ESP_OK)
    {
        FreeSongs(ppSongs, Count);
        return Result;
    }
    if (pppSongs != NULL) *pppSongs = ppSongs;
    *pCount = Count;
    return ESP_OK;
}

// Saves a list as a .m3u8 file, via a temporary file. The card must be mounted.
static esp_err_t WriteFile(const char *pFile, char *const *ppSongs, size_t Count)
{
    char Path[kPathSize], Temp[kPathSize + 8];
    if (!PathFor(pFile, Path, sizeof(Path))) return ESP_ERR_INVALID_SIZE;
    snprintf(Temp, sizeof(Temp), "%s.tmp", Path);
    FILE *pOut = fopen(Temp, "w");
    if (pOut == NULL) return ESP_FAIL;
    bool Ok = fputs("#EXTM3U\n", pOut) >= 0;
    for (size_t k = 0; Ok && k < Count; ++k)
        Ok = fprintf(pOut, "../%s\n", ppSongs[k]) > 0;
    Ok = fclose(pOut) == 0 && Ok;
    if (!Ok)
    {
        (void)unlink(Temp);
        return ESP_FAIL;
    }
    (void)unlink(Path);                 // FAT can't rename over a file
    return rename(Temp, Path) == 0 ? ESP_OK : ESP_FAIL;
}

static int CompareInfo(const void *pA, const void *pB)
{
    return strcasecmp(((const Info_t *)pA)->File, ((const Info_t *)pB)->File);
}

// Rereads the list of playlists (positions may change, so any open playlist
// is closed). The card must be mounted.
static esp_err_t ReadList(void)
{
    Playlists_Close();
    FreeList();

    DIR *pDir = opendir(PLAYLISTS_DIR);
    if (pDir == NULL) return ESP_OK;        // no folder yet: no playlists
    List = calloc(kPlaylists_Max, sizeof(Info_t));
    if (List == NULL)
    {
        closedir(pDir);
        return ESP_ERR_NO_MEM;
    }
    struct dirent *pEntry;
    while ((pEntry = readdir(pDir)) != NULL && ListCount < kPlaylists_Max)
    {
        if (!IsPlaylistFile(pEntry->d_name) || strlen(pEntry->d_name) >= kAnyNameSize) continue;
        List[ListCount].File = strdup(pEntry->d_name);
        if (List[ListCount].File == NULL)
        {
            closedir(pDir);
            FreeList();
            return ESP_ERR_NO_MEM;
        }
        ++ListCount;
    }
    closedir(pDir);
    qsort(List, ListCount, sizeof(Info_t), CompareInfo);
    for (size_t k = 0; k < ListCount; ++k)
    {
        size_t Count = 0;
        (void)ReadFile(List[k].File, NULL, &Count);
        List[k].Songs = (uint16_t)Count;
    }
    return ESP_OK;
}

static size_t FindFile(const char *pFile)
{
    for (size_t k = 0; k < ListCount; ++k)
        if (strcasecmp(List[k].File, pFile) == 0) return k;
    return SIZE_MAX;
}

// ---------------------------------------------------------------------------
// The list of playlists
// ---------------------------------------------------------------------------
esp_err_t Playlists_Refresh(size_t *pCount)
{
    if (pCount != NULL) *pCount = 0;
    sdmmc_card_t *pCard = NULL;
    esp_err_t Result = Mount(&pCard);
    if (Result != ESP_OK) return Result;
    Result = Unmount(pCard, ReadList());
    if (pCount != NULL) *pCount = ListCount;
    return Result;
}

size_t Playlists_Count(void) { return ListCount; }

// Characters a FAT file name can't hold are stored as their full-width
// twins (UTF-8, 3 bytes each): a playlist called "<3 ROCK?" is the file
// "＜3 ROCK？.m3u8", and shows as "<3 ROCK?" again.
static const struct {
    char Ascii;
    const char *pWide;
} kWideSwaps[] = {
    {'<', "\xEF\xBC\x9C"}, {'>', "\xEF\xBC\x9E"}, {'?', "\xEF\xBC\x9F"}, {':', "\xEF\xBC\x9A"},
    {'*', "\xEF\xBC\x8A"}, {'|', "\xEF\xBD\x9C"}, {'"', "\xEF\xBC\x82"}, {'/', "\xEF\xBC\x8F"},
    {'\\', "\xEF\xBC\xBC"},
};

// Name -> file name (without extension). false: doesn't fit.
static bool NameToFile(const char *pName, char *pOut, size_t OutSize)
{
    size_t n = 0;
    for (; *pName != '\0'; ++pName)
    {
        const char *pPart = NULL;
        for (size_t k = 0; k < sizeof(kWideSwaps) / sizeof(kWideSwaps[0]); ++k)
            if (kWideSwaps[k].Ascii == *pName) pPart = kWideSwaps[k].pWide;
        const size_t Length = pPart != NULL ? strlen(pPart) : 1;
        if (n + Length + 1 > OutSize) return false;
        memcpy(pOut + n, pPart != NULL ? pPart : pName, Length);
        n += Length;
    }
    pOut[n] = '\0';
    return true;
}

const char *Playlists_NameAt(size_t Index)
{
    static char Name[kAnyNameSize];
    if (Index >= ListCount) return NULL;
    const char *p = List[Index].File;
    const char *pDot = strrchr(p, '.');
    size_t n = 0;
    while (*p != '\0' && p != pDot && n + 1 < sizeof(Name))
    {
        char Ascii = 0;
        for (size_t k = 0; k < sizeof(kWideSwaps) / sizeof(kWideSwaps[0]); ++k)
            if (strncmp(p, kWideSwaps[k].pWide, 3) == 0) Ascii = kWideSwaps[k].Ascii;
        Name[n++] = Ascii != 0 ? Ascii : *p;
        p += Ascii != 0 ? 3 : 1;
    }
    Name[n] = '\0';
    return Name;
}

uint16_t Playlists_SongCountAt(size_t Index)
{
    return Index < ListCount ? List[Index].Songs : 0;
}

void Playlists_Release(void)
{
    Playlists_Close();
    FreeList();
}

esp_err_t Playlists_Create(size_t *pIndex)
{
    sdmmc_card_t *pCard = NULL;
    esp_err_t Result = Mount(&pCard);
    if (Result != ESP_OK) return Result;

    (void)mkdir(PLAYLISTS_DIR, 0777);
    Result = ReadList();
    char File[kFileNameSize] = "";
    if (Result == ESP_OK && ListCount >= kPlaylists_Max) Result = ESP_ERR_NO_MEM;
    for (unsigned n = 1; Result == ESP_OK && n < 1000; ++n)
    {
        char Base[kFileNameSize];
        snprintf(Base, sizeof(Base), "PLAYLIST %u.m3u", n);
        snprintf(File, sizeof(File), "PLAYLIST %u.m3u8", n);
        if (FindFile(File) == SIZE_MAX && FindFile(Base) == SIZE_MAX) break;
        File[0] = '\0';
    }
    if (Result == ESP_OK && File[0] == '\0') Result = ESP_ERR_NO_MEM;
    if (Result == ESP_OK) Result = WriteFile(File, NULL, 0);
    if (Result == ESP_OK) Result = ReadList();
    Result = Unmount(pCard, Result);
    if (Result == ESP_OK && pIndex != NULL)
    {
        *pIndex = FindFile(File);
        if (*pIndex == SIZE_MAX) Result = ESP_FAIL;
    }
    return Result;
}

esp_err_t Playlists_Delete(size_t Index)
{
    if (Index >= ListCount) return ESP_ERR_INVALID_ARG;
    sdmmc_card_t *pCard = NULL;
    esp_err_t Result = Mount(&pCard);
    if (Result != ESP_OK) return Result;
    char Path[kPathSize];
    if (!PathFor(List[Index].File, Path, sizeof(Path))) Result = ESP_ERR_INVALID_SIZE;
    else if (unlink(Path) != 0) Result = ESP_FAIL;
    const esp_err_t Reread = ReadList();
    return Unmount(pCard, Result != ESP_OK ? Result : Reread);
}

// Printable ASCII (the ones FAT refuses go in as full-width twins) and UTF-8:
// the rename screen types only ASCII, but keeps what a computer put there.
static bool ValidNameChar(char c)
{
    return (unsigned char)c >= ' ' && c != 0x7F;
}

esp_err_t Playlists_Rename(size_t Index, const char *pNewName, size_t *pIndex)
{
    if (Index >= ListCount || pNewName == NULL) return ESP_ERR_INVALID_ARG;

    // Trim spaces at both ends; FAT drops trailing spaces and dots anyway.
    while (*pNewName == ' ') ++pNewName;
    size_t Length = strlen(pNewName);
    while (Length > 0 && (pNewName[Length - 1] == ' ' || pNewName[Length - 1] == '.')) --Length;
    if (Length == 0) return ESP_ERR_INVALID_ARG;
    for (size_t k = 0; k < Length; ++k)
        if (!ValidNameChar(pNewName[k])) return ESP_ERR_INVALID_ARG;

    // Names this long are kept off the stack: the menu's is small.
    char *const pName = strndup(pNewName, Length);
    char *const pOldFile = strdup(List[Index].File);        // rereading the list frees it
    char *const pNewFile = malloc(kAnyNameSize);
    esp_err_t Result = pName != NULL && pOldFile != NULL && pNewFile != NULL ? ESP_OK : ESP_ERR_NO_MEM;
    bool Same = false;
    if (Result == ESP_OK)
    {
        const char *pExt = strrchr(pOldFile, '.');
        if (pExt == NULL) pExt = ".m3u8";
        const size_t ExtLength = strlen(pExt);
        if (ExtLength >= kAnyNameSize || !NameToFile(pName, pNewFile, kAnyNameSize - ExtLength))
            Result = ESP_ERR_INVALID_SIZE;
        else
        {
            memcpy(pNewFile + strlen(pNewFile), pExt, ExtLength + 1);
            Same = strcmp(pNewFile, pOldFile) == 0;
            const size_t Existing = FindFile(pNewFile);
            if (Existing != SIZE_MAX && Existing != Index) Result = ESP_ERR_INVALID_STATE;
        }
    }
    free(pName);
    sdmmc_card_t *pCard = NULL;
    if (Result == ESP_OK && !Same) Result = Mount(&pCard);
    if (Result != ESP_OK || Same)
    {
        if (Result == ESP_OK && pIndex != NULL) *pIndex = Index;
        free(pOldFile);
        free(pNewFile);
        return Result;
    }
    char From[kPathSize], To[kPathSize];
    if (!PathFor(pOldFile, From, sizeof(From)) || !PathFor(pNewFile, To, sizeof(To)))
        Result = ESP_ERR_INVALID_SIZE;
    else if (rename(From, To) != 0)
    {
        // Same name with different capitals: FAT needs a detour.
        char Temp[kPathSize + 8];
        snprintf(Temp, sizeof(Temp), "%s.ren", From);
        Result = ESP_FAIL;
        if (rename(From, Temp) == 0)
        {
            if (rename(Temp, To) == 0) Result = ESP_OK;
            else (void)rename(Temp, From);          // name taken after all: put it back
        }
    }
    const esp_err_t Reread = ReadList();
    Result = Unmount(pCard, Result != ESP_OK ? Result : Reread);
    const size_t NewIndex = FindFile(Result == ESP_OK ? pNewFile : pOldFile);
    free(pOldFile);
    free(pNewFile);
    if (pIndex != NULL) *pIndex = NewIndex != SIZE_MAX ? NewIndex : 0;
    return Result;
}

static int CompareNames(const void *pA, const void *pB)
{
    return strcasecmp(*(char *const *)pA, *(char *const *)pB);
}

esp_err_t Playlists_Add(size_t Index, const char *pFullPath, bool Folder, size_t *pAdded)
{
    if (pAdded != NULL) *pAdded = 0;
    if (Index >= ListCount || pFullPath == NULL) return ESP_ERR_INVALID_ARG;
    const size_t RootLength = strlen(PLAYLISTS_ROOT);
    if (strncmp(pFullPath, PLAYLISTS_ROOT "/", RootLength + 1) != 0) return ESP_ERR_INVALID_ARG;
    const char *pRelative = pFullPath + RootLength + 1;

    sdmmc_card_t *pCard = NULL;
    esp_err_t Result = Mount(&pCard);
    if (Result != ESP_OK) return Result;

    char **ppSongs = NULL;
    size_t Count = 0;
    Result = ReadFile(List[Index].File, &ppSongs, &Count);

    // What to add: the file, or the folder's MP3s in name order.
    char **ppNew = NULL;
    size_t NewCount = 0;
    if (Result == ESP_OK && !Folder)
    {
        ppNew = calloc(1, sizeof(char *));
        if (ppNew == NULL || (ppNew[0] = strdup(pRelative)) == NULL) Result = ESP_ERR_NO_MEM;
        else NewCount = 1;
    }
    else if (Result == ESP_OK)
    {
        DIR *pDir = opendir(pFullPath);
        ppNew = calloc(kPlaylists_MaxSongs, sizeof(char *));
        if (pDir == NULL) Result = ESP_FAIL;
        else if (ppNew == NULL) Result = ESP_ERR_NO_MEM;
        struct dirent *pEntry;
        while (Result == ESP_OK && (pEntry = readdir(pDir)) != NULL && NewCount < kPlaylists_MaxSongs)
        {
            if (pEntry->d_name[0] == '.' || !HasExtension(pEntry->d_name, ".mp3")) continue;
            if (pEntry->d_type == DT_DIR) continue;
            char Song[kPathSize];
            const int n = snprintf(Song, sizeof(Song), "%s/%s", pRelative, pEntry->d_name);
            if (n <= 0 || (size_t)n >= sizeof(Song)) continue;
            if ((ppNew[NewCount] = strdup(Song)) == NULL) Result = ESP_ERR_NO_MEM;
            else ++NewCount;
        }
        if (pDir != NULL) closedir(pDir);
        if (Result == ESP_OK) qsort(ppNew, NewCount, sizeof(char *), CompareNames);
    }

    // Merge, skipping songs that are already there.
    size_t Added = 0;
    bool Full = false;
    for (size_t k = 0; Result == ESP_OK && k < NewCount; ++k)
    {
        bool Present = false;
        for (size_t j = 0; j < Count && !Present; ++j) Present = strcmp(ppSongs[j], ppNew[k]) == 0;
        if (Present) continue;
        if (Count >= kPlaylists_MaxSongs) { Full = true; break; }
        ppSongs[Count++] = ppNew[k];
        ppNew[k] = NULL;
        ++Added;
    }
    if (Result == ESP_OK && Added > 0) Result = WriteFile(List[Index].File, ppSongs, Count);
    if (Result == ESP_OK)
    {
        List[Index].Songs = (uint16_t)Count;
        if (OpenIndex == Index)
        {
            // Keep the open copy in step.
            FreeSongs(Songs, SongCount);
            Songs = ppSongs;
            SongCount = Count;
            ppSongs = NULL;
        }
    }
    FreeSongs(ppSongs, Count);
    FreeSongs(ppNew, NewCount);
    Result = Unmount(pCard, Result);
    if (pAdded != NULL) *pAdded = Added;
    if (Result == ESP_OK && Full && Added == 0) Result = ESP_ERR_NO_MEM;
    return Result;
}

// ---------------------------------------------------------------------------
// One playlist
// ---------------------------------------------------------------------------
esp_err_t Playlists_Open(size_t Index, size_t *pCount)
{
    if (pCount != NULL) *pCount = 0;
    if (Index >= ListCount) return ESP_ERR_INVALID_ARG;
    Playlists_Close();
    sdmmc_card_t *pCard = NULL;
    esp_err_t Result = Mount(&pCard);
    if (Result != ESP_OK) return Result;
    Result = Unmount(pCard, ReadFile(List[Index].File, &Songs, &SongCount));
    if (Result != ESP_OK)
    {
        Songs = NULL;
        SongCount = 0;
        return Result;
    }
    OpenIndex = Index;
    List[Index].Songs = (uint16_t)SongCount;
    if (pCount != NULL) *pCount = SongCount;
    return ESP_OK;
}

bool Playlists_IsOpen(void) { return OpenIndex != SIZE_MAX; }
size_t Playlists_OpenIndex(void) { return OpenIndex; }
size_t Playlists_SongCount(void) { return SongCount; }

const char *Playlists_SongAt(size_t Song)
{
    return Song < SongCount ? Songs[Song] : NULL;
}

esp_err_t Playlists_RemoveSong(size_t Song)
{
    if (OpenIndex >= ListCount || Song >= SongCount) return ESP_ERR_INVALID_ARG;
    sdmmc_card_t *pCard = NULL;
    esp_err_t Result = Mount(&pCard);
    if (Result != ESP_OK) return Result;

    char *pRemoved = Songs[Song];
    memmove(&Songs[Song], &Songs[Song + 1], (SongCount - Song - 1) * sizeof(char *));
    --SongCount;
    Result = Unmount(pCard, WriteFile(List[OpenIndex].File, Songs, SongCount));
    if (Result != ESP_OK)
    {
        // Put it back so the screen matches the file.
        memmove(&Songs[Song + 1], &Songs[Song], (SongCount - Song) * sizeof(char *));
        Songs[Song] = pRemoved;
        ++SongCount;
        return Result;
    }
    free(pRemoved);
    List[OpenIndex].Songs = (uint16_t)SongCount;
    return ESP_OK;
}

void Playlists_Close(void)
{
    FreeSongs(Songs, SongCount);
    Songs = NULL;
    SongCount = 0;
    OpenIndex = SIZE_MAX;
}

esp_err_t Playlists_CopySongs(char ***pppSongs, size_t *pCount)
{
    if (pppSongs == NULL || pCount == NULL) return ESP_ERR_INVALID_ARG;
    *pppSongs = NULL;
    *pCount = 0;
    if (SongCount == 0) return ESP_ERR_NOT_FOUND;
    char **ppCopy = calloc(SongCount, sizeof(char *));
    if (ppCopy == NULL) return ESP_ERR_NO_MEM;
    for (size_t k = 0; k < SongCount; ++k)
    {
        if ((ppCopy[k] = strdup(Songs[k])) == NULL)
        {
            FreeSongs(ppCopy, k);
            return ESP_ERR_NO_MEM;
        }
    }
    *pppSongs = ppCopy;
    *pCount = SongCount;
    return ESP_OK;
}

// ---------------------------------------------------------------------------
// Console: "playlist ls" / "playlist show <n>"
// ---------------------------------------------------------------------------
static int PlaylistCommand(int argc, char **argv)
{
    const char *pVerb = argc > 1 ? argv[1] : "ls";
    size_t Count = 0;
    esp_err_t Result = Playlists_Refresh(&Count);
    if (Result == ESP_OK && strcmp(pVerb, "show") == 0 && argc > 2)
    {
        const size_t Index = (size_t)atoi(argv[2]);
        Result = Playlists_Open(Index, &Count);
        if (Result == ESP_OK)
        {
            printf("%s (%u songs)\n", Playlists_NameAt(Index), (unsigned)Count);
            for (size_t k = 0; k < Count; ++k) printf("%3u %s\n", (unsigned)k, Playlists_SongAt(k));
        }
        Playlists_Close();
    }
    else if (Result == ESP_OK && strcmp(pVerb, "ls") == 0)
    {
        for (size_t k = 0; k < Count; ++k)
            printf("%3u %s (%u songs)\n", (unsigned)k, Playlists_NameAt(k), (unsigned)Playlists_SongCountAt(k));
    }
    else if (Result == ESP_OK)
    {
        printf("usage: playlist ls|show <n>\n");
        return 1;
    }
    if (Result != ESP_OK)
    {
        printf("{\"error\":\"%s\"}\n", esp_err_to_name(Result));
        return 1;
    }
    return 0;
}

esp_err_t Playlists_RegisterConsoleCommand(void)
{
    const esp_console_cmd_t Command = {
        .command = "playlist",
        .help = "Playlists on the SD card: ls | show <n>",
        .hint = NULL,
        .func = PlaylistCommand,
        .argtable = NULL,
    };
    return esp_console_cmd_register(&Command);
}
