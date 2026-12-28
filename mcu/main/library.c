#include "library.h"

#include "artist_sort.h"
#include "id3.h"
#include "lang.h"
#include "sd_card.h"

#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "ff.h"
#include "diskio_sdmmc.h"      // (after ff.h, whose types it uses)
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#ifndef MUSIC_ROOT                  // (a test's folder)
#define MUSIC_ROOT "/sdcard/MUSIC"
#endif

enum {
    kSlots = 3,                     // the current index, one a queue may still use, a new one
    kPathSize = 300,                // below MUSIC, as in the player
    kMaxDepth = 10,                 // folders in folders
    kMaxSongs = 65535,              // the player's queue counts in 16 bits
    kKeySize = 80,                  // one song in a list being sorted
    kSortMax = 16 * 1024,           // RAM for sorting: as much as there is, within reason
    kSortMin = 3 * 1024,
    kSortReserve = 12 * 1024,       // left for Bluetooth and the game (for a few seconds)
    kMaxWays = 16,
    kLookAhead = 64,                // songs of the old index to look through for one
    kRowCache = 16,
    kRowName = 100,
    kPageRows = 5,
    kTaskStack = 5 * 1024,
    kTaskPriority = 2,              // below the music and the menu
};

// ---------------------------------------------------------------------------
// The index file
// ---------------------------------------------------------------------------
// Header, then the songs (SongHead_t and their strings, in folder order), then
// for each view: the songs' places in its order (4 bytes each), its groups,
// and for artists, genres and years each group's albums. Artists are listed by
// last name, so their groups aren't in the order of their songs. Written with an empty
// header first, so a half-written file is never used.
#define INDEX_MAGIC "BTLIB04"

typedef struct {
    uint32_t Order;
    uint32_t Groups, NumGroups;
    uint32_t Subs, NumSubs;
} ViewHead_t;

typedef struct {
    char Magic[8];
    uint32_t Sequence;              // the highest one is current
    uint32_t Songs;
    uint64_t Signature;             // of the files it was made from
    uint32_t NamesSignature;        // of what says who is a person, who a band
    ViewHead_t View[kNumLibViews];
    uint32_t Check;
} Header_t;

typedef struct {
    uint32_t Song;                  // place of its first song (for the name)
    uint32_t First, Count;          // in the view's order
    uint32_t FirstSub, NumSubs;     // its albums
    uint32_t Letter;                // artists: the first letter they're sorted by
} Group_t;

typedef struct {
    uint16_t Size;                  // with the strings
    uint16_t Year, Track;
    uint8_t Disc;
    uint8_t Reserved;
    uint32_t FileSize, FileTime;    // as the folder has them
    uint32_t AlbumId;               // tells albums with the same name apart
} SongHead_t;

// Path (below MUSIC), title, artist (the album's, normally), album, genre, and
// how the tags sort the artist.
enum { kText_Path, kText_Title, kText_Artist, kText_Album, kText_Genre, kText_ArtistSort, kNumTexts };
enum { kMaxText = kPathSize + 96 + 64 + 64 + 48 + 64 };

typedef struct {
    SongHead_t H;
    char Text[kMaxText];
    const char *p[kNumTexts];
} Song_t;

static void SlotPath(int Slot, char *pPath, size_t Size)
{
    snprintf(pPath, Size, MUSIC_ROOT "/.library%d.bin", Slot + 1);
}

static uint32_t Hash(uint32_t h, const void *pData, size_t Size)
{
    const uint8_t *p = pData;           // FNV-1a
    while (Size-- > 0) h = (h ^ *p++) * 16777619u;
    return h;
}
#define HASH_START 2166136261u

static bool ReadAt(FILE *pFile, uint32_t At, void *pData, size_t Size)
{
    return fseek(pFile, (long)At, SEEK_SET) == 0 && fread(pData, 1, Size, pFile) == Size;
}

static bool ReadHeader(FILE *pFile, Header_t *pHeader)
{
    return ReadAt(pFile, 0, pHeader, sizeof(*pHeader)) &&
           memcmp(pHeader->Magic, INDEX_MAGIC, sizeof(pHeader->Magic)) == 0 &&
           pHeader->Check == Hash(HASH_START, pHeader, offsetof(Header_t, Check));
}

// The next song from where the file is.
static bool ReadSong(FILE *pFile, Song_t *pSong)
{
    if (fread(&pSong->H, 1, sizeof(pSong->H), pFile) != sizeof(pSong->H)) return false;
    if (pSong->H.Size < sizeof(pSong->H) + kNumTexts || pSong->H.Size > sizeof(pSong->H) + kMaxText) return false;
    const size_t n = pSong->H.Size - sizeof(pSong->H);
    if (fread(pSong->Text, 1, n, pFile) != n || pSong->Text[n - 1] != '\0') return false;
    const char *p = pSong->Text;
    for (int k = 0; k < kNumTexts; ++k)
    {
        if (p >= pSong->Text + n) return false;
        pSong->p[k] = p;
        p += strlen(p) + 1;
    }
    return true;
}

static bool ReadSongAt(FILE *pFile, uint32_t At, Song_t *pSong)
{
    return fseek(pFile, (long)At, SEEK_SET) == 0 && ReadSong(pFile, pSong);
}

// ---------------------------------------------------------------------------
// Sorting names
// ---------------------------------------------------------------------------
// Names are compared by a simplified copy: small letters, no accents, no
// leading "The" / "A" / "An", hiragana for katakana, and numbers by value
// ("2" before "10"). Its bytes compare in alphabetical order.
static uint32_t NextChar(const char **pp)
{
    const uint8_t *p = (const uint8_t *)*pp;
    uint32_t c = p[0];
    int More = c < 0xC0 ? 0 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
    if (More > 0) c &= 0x3Fu >> More;
    ++p;
    while (More-- > 0 && (*p & 0xC0) == 0x80) c = c << 6 | (*p++ & 0x3F);
    *pp = (const char *)p;
    return c;
}

// An accent of its own after its letter, as in names from a Mac ("e" + "´").
static bool IsAccent(uint32_t c) { return c >= 0x300 && c <= 0x36F; }

static uint32_t SimpleChar(uint32_t c)
{
    static const char kLatin1[] = "aaaaaaaceeeeiiiidnooooo*ouuuuyts";
    static const char kLatinA[] =
        "aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiiiiijjkkkllllllllll"
        "nnnnnnnnnoooooooorrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";
    if (c < 0x80) return c >= 'A' && c <= 'Z' ? c + 32 : c;
    if (c == 0xA0 || c == 0x3000) return ' ';
    if (c >= 0xC0 && c <= 0xFF && c != 0xD7 && c != 0xF7) return c == 0xFF ? 'y' : (uint8_t)kLatin1[(c - 0xC0) & 31];
    if (c >= 0x100 && c <= 0x17F) return (uint8_t)kLatinA[c - 0x100];
    if (c >= 0x386 && c <= 0x3CE)                               // Greek
    {
        static const struct { uint16_t From, To; } kAccents[] = {
            {0x386, 0x3B1}, {0x388, 0x3B5}, {0x389, 0x3B7}, {0x38A, 0x3B9}, {0x38C, 0x3BF}, {0x38E, 0x3C5},
            {0x38F, 0x3C9}, {0x3AC, 0x3B1}, {0x3AD, 0x3B5}, {0x3AE, 0x3B7}, {0x3AF, 0x3B9}, {0x3CC, 0x3BF},
            {0x3CD, 0x3C5}, {0x3CE, 0x3C9}, {0x3C2, 0x3C3},
        };
        for (size_t k = 0; k < sizeof(kAccents) / sizeof(kAccents[0]); ++k)
            if (kAccents[k].From == c) return kAccents[k].To;
        return c >= 0x391 && c <= 0x3A9 ? c + 0x20 : c;
    }
    if (c >= 0x400 && c <= 0x451)                               // Cyrillic
    {
        if (c == 0x401 || c == 0x451) return 0x435;             // Ё with Е
        return c < 0x410 ? c + 0x50 : c < 0x430 ? c + 0x20 : c;
    }
    if (c >= 0x30A1 && c <= 0x30F6) return c - 0x60;            // katakana
    if (c >= 0xFF01 && c <= 0xFF5E) return SimpleChar(c - 0xFEE0);  // full width
    return c;
}

static const char *SkipArticle(const char *p)
{
    static const char *const kArticles[] = {"the ", "a ", "an "};
    while (*p == ' ') ++p;
    // "...Baby One More Time" is under B, "(What's the Story)" under W.
    for (const char *q = p; *q != '\0';)
    {
        p = q;
        const uint32_t c = NextChar(&q);
        if (strchr(" .'\"([", (int)(c < 0x80 ? c : 'x')) == NULL && c != 0xA1 && c != 0xBF && c != 0xAB &&
            !(c >= 0x2018 && c <= 0x201F) && c != 0x2026 && !(c >= 0x3008 && c <= 0x3011)) break;
    }
    for (size_t k = 0; k < 3; ++k)
    {
        const size_t n = strlen(kArticles[k]);
        if (strncasecmp(p, kArticles[k], n) == 0 && p[n] != '\0') return p + n;
    }
    return p;
}

typedef struct { uint8_t *p; size_t Size, Used; uint32_t Hash; } KeyOut_t;

static void PutByte(KeyOut_t *k, uint32_t b)
{
    const uint8_t Byte = (uint8_t)b;
    if (k->Used < k->Size) k->p[k->Used++] = Byte;
    k->Hash = (k->Hash ^ Byte) * 16777619u;
}

static void PutChar(KeyOut_t *k, uint32_t c)
{
    if (c < 0x80) { PutByte(k, c); return; }
    if (c < 0x800) PutByte(k, 0xC0 | c >> 6);
    else
    {
        if (c < 0x10000) PutByte(k, 0xE0 | c >> 12);
        else { PutByte(k, 0xF0 | c >> 18); PutByte(k, 0x80 | (c >> 12 & 63)); }
        PutByte(k, 0x80 | (c >> 6 & 63));
    }
    PutByte(k, 0x80 | (c & 63));
}

// The simplified text in Size bytes (zeros after it). Returns a hash of all of
// it, 0 for no text, which sorts last.
static uint32_t TextKey(const char *pText, uint8_t *pKey, size_t Size)
{
    if (pText[0] == '\0')
    {
        memset(pKey, 0xFF, Size);
        return 0;
    }
    memset(pKey, 0, Size);
    KeyOut_t k = {pKey, Size, 0, HASH_START};
    for (const char *p = SkipArticle(pText); *p != '\0';)
    {
        if (*p >= '0' && *p <= '9')
        {
            while (p[0] == '0' && p[1] >= '0' && p[1] <= '9') ++p;
            size_t n = 0;
            while (p[n] >= '0' && p[n] <= '9') ++n;
            PutByte(&k, '0' + (n < 9 ? n : 9));     // longer numbers are bigger
            while (n-- > 0) PutByte(&k, (uint8_t)*p++);
            continue;
        }
        const uint32_t c = NextChar(&p);
        if (!IsAccent(c)) PutChar(&k, SimpleChar(c));
    }
    return k.Hash != 0 ? k.Hash : 1;
}

// A name's first letter for jumping through a list: 1 for digits and signs.
static uint32_t FirstLetter(const char *pText)
{
    if (pText[0] == '\0') return UINT32_MAX;
    const char *p = SkipArticle(pText);
    uint32_t c;
    do c = NextChar(&p); while (IsAccent(c));
    c = SimpleChar(c);
    return c < 'a' ? 1 : c;
}

static void Put32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static uint32_t Get32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

// How many bytes of a view's keys tell its groups apart, and their albums.
static const struct { uint8_t Group, Album; } kKeyParts[kNumLibViews] = {
    [kLibView_Artists] = {30, 56},
    [kLibView_Albums]  = {34, 0},
    [kLibView_Songs]   = {0, 0},
    [kLibView_Genres]  = {22, 54},
    [kLibView_Years]   = {2, 46},
};

static uint8_t *NameKey(uint8_t *p, const char *pText, size_t Size, uint32_t Id)
{
    const uint32_t h = TextKey(pText, p, Size - 4);
    Put32(p + Size - 4, h == 0 ? UINT32_MAX : h ^ Id * 2654435761u);
    return p + Size;
}

static void MakeKey(LibraryView_t View, const Song_t *pSong, uint32_t At, uint8_t *pKey)
{
    uint8_t *p = pKey, *const pEnd = pKey + kKeySize - 4;
    const uint32_t AlbumId = pSong->H.AlbumId;
    if (View == kLibView_Songs)
    {
        (void)TextKey(pSong->p[kText_Title], p, 50);
        (void)TextKey(pSong->p[kText_Artist], p + 50, 26);
        Put32(pEnd, At);
        return;
    }
    if (View == kLibView_Artists) p = NameKey(p, pSong->p[kText_Artist], kKeyParts[View].Group, 0);
    else if (View == kLibView_Genres) p = NameKey(p, pSong->p[kText_Genre], kKeyParts[View].Group, 0);
    else if (View == kLibView_Years)
    {
        const uint16_t y = pSong->H.Year != 0 ? (uint16_t)(0xFFFE - pSong->H.Year) : 0xFFFF;    // newest first
        *p++ = y >> 8;
        *p++ = (uint8_t)y;
    }
    p = NameKey(p, pSong->p[kText_Album], View == kLibView_Albums ? kKeyParts[View].Group
                                                                  : kKeyParts[View].Album - kKeyParts[View].Group, AlbumId);
    // Songs with a track number first (no disc number means disc 1).
    const uint16_t Track = pSong->H.Track != 0 ? pSong->H.Track : 0xFFFF;
    *p++ = Track == 0xFFFF ? 0xFF : pSong->H.Disc != 0 ? pSong->H.Disc : 1;
    *p++ = Track >> 8;
    *p++ = (uint8_t)Track;
    (void)TextKey(pSong->p[kText_Title], p, (size_t)(pEnd - p));
    Put32(pEnd, At);
}

// ---------------------------------------------------------------------------
// Bringing the index up to date (its own task)
// ---------------------------------------------------------------------------
static portMUX_TYPE StateLock = portMUX_INITIALIZER_UNLOCKED;
static volatile bool Running;
static volatile bool Checked;               // the index is known to match the card
static volatile bool Changed;               // Invalidate came while Running
static volatile LibraryState_t State = kLibrary_Checking;
static volatile uint32_t Done, Total;
static volatile esp_err_t LastError;
static volatile int CurrentSlot = -1;
static volatile int QueueSlot = -1;

// A line of MUSIC/artists.txt.
typedef struct { uint32_t Name; bool Person; } Choice_t;

typedef struct Builder Builder_t;
typedef esp_err_t (*OnSong_t)(Builder_t *b);

struct Builder {
    char Drive[4];
    char Rel[kPathSize];                    // folder or song, below MUSIC
    char Path[kPathSize + 24];
    FF_DIR Dirs[kMaxDepth];
    uint16_t DirLength[kMaxDepth];
    FILINFO Info;
    uint64_t Signature;
    uint32_t Songs;

    Header_t Header;
    FILE *pOut;
    uint32_t At;                            // end of the new index
    FILE *pOld;                             // the index before: unchanged songs come from it
    uint32_t OldAt, OldLeft, Misses, Reused;
    Song_t Old, New;
    Id3Tags_t Tags;
    char OutBuffer[1024];

    uint8_t *pKeys;                         // sorting
    size_t MaxKeys;
    uint32_t Keys;                          // how many are being sorted
    LibraryView_t View;
    uint32_t KeyAt;                         // the next song to make a key of
    Choice_t *pChoices;                     // from MUSIC/artists.txt
    size_t NumChoices;
    bool SortTags;                          // some song has one
    bool Late;                              // no RAM to sort artists again: next time
    uint8_t Small[512];
};

static bool IsMp3(const char *pName)
{
    const char *pDot = strrchr(pName, '.');
    return pDot != NULL && strcasecmp(pDot, ".mp3") == 0;
}

static esp_err_t FromFatFs(FRESULT Result)
{
    return Result == FR_OK ? ESP_OK : Result == FR_NOT_ENOUGH_CORE ? ESP_ERR_NO_MEM : ESP_FAIL;
}

// Calls OnSong for every MP3, folder by folder (b->Rel, b->Info). Hidden files
// such as macOS's "._song.mp3" are skipped. FATFS directly: it gives sizes and
// dates along with the names.
static esp_err_t Walk(Builder_t *b, OnSong_t OnSong)
{
    int Depth = 0;
    b->Rel[0] = '\0';
    b->DirLength[0] = 0;
    b->Songs = 0;
    snprintf(b->Path, sizeof(b->Path), "%s/MUSIC", b->Drive);
    const FRESULT Root = f_opendir(&b->Dirs[0], b->Path);
    if (Root == FR_NO_PATH || Root == FR_NO_FILE) return ESP_OK;    // no MUSIC folder yet
    if (Root != FR_OK) return FromFatFs(Root);

    esp_err_t Result = ESP_OK;
    while (Result == ESP_OK && Depth >= 0)
    {
        const size_t Length = b->DirLength[Depth];
        b->Rel[Length] = '\0';
        Result = FromFatFs(f_readdir(&b->Dirs[Depth], &b->Info));
        if (Result != ESP_OK) break;
        const char *pName = b->Info.fname;
        if (pName[0] == '\0')
        {
            (void)f_closedir(&b->Dirs[Depth--]);
            continue;
        }
        if (pName[0] == '.') continue;
        const bool Folder = (b->Info.fattrib & AM_DIR) != 0;
        if (!Folder && !IsMp3(pName)) continue;
        const int n = snprintf(b->Rel + Length, sizeof(b->Rel) - Length, Length > 0 ? "/%s" : "%s", pName);
        if (n < 0 || Length + (size_t)n >= sizeof(b->Rel) - sizeof(MUSIC_ROOT)) continue;   // as the player: 300 with MUSIC
        if (!Folder)
        {
            if (b->Songs >= kMaxSongs) continue;
            Result = OnSong(b);
            ++b->Songs;
            continue;
        }
        if (Depth + 1 >= kMaxDepth) continue;
        snprintf(b->Path, sizeof(b->Path), "%s/MUSIC/%s", b->Drive, b->Rel);
        const FRESULT Opened = f_opendir(&b->Dirs[Depth + 1], b->Path);
        if (Opened == FR_NOT_ENOUGH_CORE) Result = ESP_ERR_NO_MEM;
        if (Opened != FR_OK) continue;
        b->DirLength[++Depth] = (uint16_t)(Length + (size_t)n);
    }
    while (Depth >= 0) (void)f_closedir(&b->Dirs[Depth--]);
    return Result;
}

static uint32_t FileTime(const Builder_t *b) { return (uint32_t)b->Info.fdate << 16 | b->Info.ftime; }

static esp_err_t SignSong(Builder_t *b)
{
    const uint32_t Facts[2] = {(uint32_t)b->Info.fsize, FileTime(b)};
    uint64_t h = b->Signature;
    for (const uint8_t *p = (const uint8_t *)b->Rel; *p != 0; ++p) h = (h ^ *p) * 1099511628211ull;
    for (size_t k = 0; k < sizeof(Facts); ++k) h = (h ^ ((const uint8_t *)Facts)[k]) * 1099511628211ull;
    b->Signature = h;
    return ESP_OK;
}

// The song in the index before, if it is there and the file is still the same.
// Songs come in the same order as then, so it is normally the next one.
static bool FindOld(Builder_t *b)
{
    if (b->pOld == NULL || b->OldLeft == 0) return false;
    const uint32_t Look = b->Misses >= 5 ? 2 : kLookAhead >> b->Misses;
    uint32_t At = b->OldAt;
    if (fseek(b->pOld, (long)At, SEEK_SET) != 0) return false;
    for (uint32_t k = 0; k < Look && k < b->OldLeft; ++k)
    {
        if (!ReadSong(b->pOld, &b->Old)) break;
        At += b->Old.H.Size;
        if (strcmp(b->Old.p[kText_Path], b->Rel) != 0) continue;
        b->OldAt = At;
        b->OldLeft -= k + 1;
        b->Misses = 0;
        return b->Old.H.FileSize == (uint32_t)b->Info.fsize && b->Old.H.FileTime == FileTime(b);
    }
    ++b->Misses;
    return false;
}

// Two albums can have the same name ("Greatest Hits"). They're told apart by
// the album's artist, or without that tag by the folder. "Album/CD 1" and
// "Album/CD 2" count as one folder.
static uint32_t AlbumIdOf(const Builder_t *b)
{
    uint8_t Unused[4];
    if (b->Tags.AlbumArtist[0] != '\0') return TextKey(b->Tags.AlbumArtist, Unused, sizeof(Unused));
    const char *pEnd = strrchr(b->Rel, '/');
    if (pEnd == NULL) return 0;
    const char *pName = pEnd;
    while (pName > b->Rel && pName[-1] != '/') --pName;
    const char *p = strncasecmp(pName, "cd", 2) == 0 ? pName + 2 :
                    strncasecmp(pName, "disc", 4) == 0 || strncasecmp(pName, "disk", 4) == 0 ? pName + 4 : NULL;
    if (p != NULL && pName > b->Rel)
    {
        while (*p == ' ' || *p == '_' || *p == '-') ++p;
        const char *const pDigits = p;
        while (*p >= '0' && *p <= '9') ++p;
        if (p == pEnd && p > pDigits) pEnd = pName - 1;
    }
    return Hash(HASH_START, b->Rel, (size_t)(pEnd - b->Rel));
}

static bool Write(Builder_t *b, const void *pData, size_t Size)
{
    b->At += (uint32_t)Size;
    return Size == 0 || fwrite(pData, 1, Size, b->pOut) == Size;
}

static esp_err_t AddSong(Builder_t *b)
{
    Done = b->Songs;
    if (FindOld(b))
    {
        ++b->Reused;
        b->SortTags = b->SortTags || b->Old.p[kText_ArtistSort][0] != '\0';
        return Write(b, &b->Old.H, sizeof(b->Old.H)) && Write(b, b->Old.Text, b->Old.H.Size - sizeof(b->Old.H))
            ? ESP_OK : ESP_FAIL;
    }
    snprintf(b->Path, sizeof(b->Path), MUSIC_ROOT "/%s", b->Rel);
    Id3Tags_t *const t = &b->Tags;
    (void)Id3_ReadPath(b->Path, t, true);
    if (t->Title[0] == '\0')
    {
        const char *pName = strrchr(b->Rel, '/');
        pName = pName != NULL ? pName + 1 : b->Rel;
        snprintf(b->Path, sizeof(b->Path), "%s", pName);
        *strrchr(b->Path, '.') = '\0';
        Id3_CopyUtf8(t->Title, sizeof(t->Title), b->Path);
    }
    // Under the album's artist, so "X feat. Y" is with X. Not for collections.
    const bool Collection = t->AlbumArtist[0] == '\0' || strcasecmp(t->AlbumArtist, "Various Artists") == 0 ||
                            strcasecmp(t->AlbumArtist, "Various") == 0 || strcasecmp(t->AlbumArtist, "VA") == 0;
    const char *const pSort = !Collection && t->AlbumArtistSort[0] != '\0' ? t->AlbumArtistSort :
                              Collection || strcmp(t->Artist, t->AlbumArtist) == 0 ? t->ArtistSort : "";
    b->SortTags = b->SortTags || pSort[0] != '\0';
    const char *const Texts[kNumTexts] = {b->Rel, t->Title, Collection ? t->Artist : t->AlbumArtist, t->Album, t->Genre, pSort};
    size_t n = 0;
    for (int k = 0; k < kNumTexts; ++k)
    {
        const size_t Length = strlen(Texts[k]) + 1;
        memcpy(b->New.Text + n, Texts[k], Length);
        n += Length;
    }
    b->New.H = (SongHead_t){
        .Size = (uint16_t)(sizeof(SongHead_t) + n), .Year = t->Year, .Track = t->Track,
        .Disc = t->Disc > 254 ? 254 : (uint8_t)t->Disc,
        .FileSize = (uint32_t)b->Info.fsize, .FileTime = FileTime(b), .AlbumId = AlbumIdOf(b),
    };
    return Write(b, &b->New.H, sizeof(b->New.H)) && Write(b, b->New.Text, n) ? ESP_OK : ESP_FAIL;
}

// --- Sorting ---------------------------------------------------------------
static int CompareKeys(const void *a, const void *b) { return memcmp(a, b, kKeySize); }

static void TempPath(int Which, char *pPath, size_t Size)
{
    snprintf(pPath, Size, MUSIC_ROOT "/.library%d.tmp", Which + 1);
}

static FILE *OpenTemp(int Which)
{
    char Path[sizeof(MUSIC_ROOT) + 24];
    TempPath(Which, Path, sizeof(Path));
    return fopen(Path, "w+b");
}

// Merges sorted runs of RunKeys keys from pIn into runs Ways times as long.
static bool MergePass(Builder_t *b, FILE *pIn, FILE *pOut, uint32_t RunKeys, size_t Ways)
{
    const size_t Block = b->MaxKeys / (Ways + 1);
    uint8_t *const pOutKeys = b->pKeys + Ways * Block * kKeySize;
    size_t OutUsed = 0;
    for (uint32_t Start = 0; Start < b->Keys; Start += (uint32_t)Ways * RunKeys)
    {
        struct { uint32_t Next, End; uint16_t At, Have; } Run[kMaxWays];
        for (size_t w = 0; w < Ways; ++w)
        {
            const uint64_t First = (uint64_t)Start + (uint64_t)w * RunKeys;
            Run[w].Next = First < b->Keys ? (uint32_t)First : b->Keys;
            Run[w].End = First + RunKeys < b->Keys ? (uint32_t)(First + RunKeys) : b->Keys;
            Run[w].At = Run[w].Have = 0;
        }
        for (;;)
        {
            int Best = -1;
            const uint8_t *pBest = NULL;
            for (size_t w = 0; w < Ways; ++w)
            {
                uint8_t *const pBlock = b->pKeys + w * Block * kKeySize;
                if (Run[w].At == Run[w].Have)
                {
                    const uint32_t Left = Run[w].End - Run[w].Next;
                    if (Left == 0) continue;
                    const size_t n = Left < Block ? Left : Block;
                    if (!ReadAt(pIn, Run[w].Next * kKeySize, pBlock, n * kKeySize)) return false;
                    Run[w].Next += (uint32_t)n;
                    Run[w].At = 0;
                    Run[w].Have = (uint16_t)n;
                }
                const uint8_t *pKey = pBlock + Run[w].At * kKeySize;
                if (pBest == NULL || memcmp(pKey, pBest, kKeySize) < 0) { pBest = pKey; Best = (int)w; }
            }
            if (Best < 0) break;
            memcpy(pOutKeys + OutUsed * kKeySize, pBest, kKeySize);
            ++Run[Best].At;
            if (++OutUsed == Block)
            {
                if (fwrite(pOutKeys, kKeySize, OutUsed, pOut) != OutUsed) return false;
                OutUsed = 0;
            }
        }
    }
    return OutUsed == 0 || fwrite(pOutKeys, kKeySize, OutUsed, pOut) == OutUsed;
}

// The sorted keys one after the other: from RAM, or from the file.
typedef struct { FILE *pFile; uint32_t Next; } KeyReader_t;

static const uint8_t *NextKey(Builder_t *b, KeyReader_t *r)
{
    const uint32_t k = r->Next++;
    if (r->pFile == NULL) return b->pKeys + k * kKeySize;
    const size_t InBuffer = k % b->MaxKeys;
    if (InBuffer == 0)
    {
        const uint32_t Left = b->Keys - k;
        const size_t n = Left < b->MaxKeys ? Left : b->MaxKeys;
        if (!ReadAt(r->pFile, k * kKeySize, b->pKeys, n * kKeySize)) return NULL;
    }
    return b->pKeys + InBuffer * kKeySize;
}

// Collects small items and writes them in blocks.
static bool AddItem(Builder_t *b, size_t *pUsed, const void *pItem, size_t Size)
{
    if (*pUsed + Size > sizeof(b->Small))
    {
        if (!Write(b, b->Small, *pUsed)) return false;
        *pUsed = 0;
    }
    memcpy(b->Small + *pUsed, pItem, Size);
    *pUsed += Size;
    return true;
}

// Writes the groups of keys that share their first Part bytes. With SubPart
// also counts the parts of each group.
static bool WriteGroups(Builder_t *b, FILE *pSorted, size_t Part, size_t SubPart, uint32_t *pCount)
{
    KeyReader_t r = {pSorted, 0};
    uint8_t Last[kKeySize];
    Group_t g = {0};
    size_t Used = 0;
    uint32_t Subs = 0;
    *pCount = 0;
    for (uint32_t k = 0; k < b->Keys; ++k)
    {
        const uint8_t *pKey = NextKey(b, &r);
        if (pKey == NULL) return false;
        const bool New = k == 0 || memcmp(pKey, Last, Part) != 0;
        if (New && k > 0 && !AddItem(b, &Used, &g, sizeof(g))) return false;
        if (New)
        {
            g = (Group_t){.Song = Get32(pKey + kKeySize - 4), .First = k, .FirstSub = Subs};
            ++*pCount;
        }
        if (SubPart > 0 && (New || memcmp(pKey, Last, SubPart) != 0)) { ++g.NumSubs; ++Subs; }
        ++g.Count;
        memcpy(Last, pKey, kKeySize);
    }
    return AddItem(b, &Used, &g, sizeof(g)) && Write(b, b->Small, Used);
}

typedef bool (*MakeKey_t)(Builder_t *b, uint32_t k, uint8_t *pKey);

// Sorts Count keys. *ppSorted: the file they're in, NULL if they fit in RAM.
static bool SortKeys(Builder_t *b, uint32_t Count, MakeKey_t Make, FILE **ppSorted)
{
    FILE *pTemp[2] = {NULL, NULL};
    int In = 0;
    b->Keys = Count;

    // Runs that fit in RAM.
    const bool InRam = Count <= b->MaxKeys;
    if (!InRam && (pTemp[0] = OpenTemp(0)) == NULL) goto Failed;
    size_t Used = 0;
    for (uint32_t k = 0; k < Count; ++k)
    {
        if (!Make(b, k, b->pKeys + Used * kKeySize)) goto Failed;
        if (++Used < b->MaxKeys && k + 1 < Count) continue;
        qsort(b->pKeys, Used, kKeySize, CompareKeys);
        if (!InRam && fwrite(b->pKeys, kKeySize, Used, pTemp[0]) != Used) goto Failed;
        Used = 0;
    }
    // Merged until it is one.
    for (uint64_t Run = b->MaxKeys; Run < Count;)
    {
        const uint32_t Runs = (uint32_t)((Count + Run - 1) / Run);
        size_t Ways = b->MaxKeys / 8;
        if (Ways > kMaxWays) Ways = kMaxWays;
        if (Ways > Runs) Ways = Runs;
        if ((pTemp[!In] = OpenTemp(!In)) == NULL) goto Failed;
        if (!MergePass(b, pTemp[In], pTemp[!In], (uint32_t)Run, Ways)) goto Failed;
        fclose(pTemp[In]);
        pTemp[In] = NULL;
        In = !In;
        Run *= Ways;
    }
    *ppSorted = pTemp[In];
    return true;
Failed:
    if (pTemp[0] != NULL) fclose(pTemp[0]);
    if (pTemp[1] != NULL) fclose(pTemp[1]);
    return false;
}

static bool SongKey(Builder_t *b, uint32_t k, uint8_t *pKey)
{
    (void)k;
    if (!ReadSong(b->pOut, &b->New)) return false;
    MakeKey(b->View, &b->New, b->KeyAt, pKey);
    b->KeyAt += b->New.H.Size;
    return true;
}

static esp_err_t MakeView(Builder_t *b, LibraryView_t View)
{
    FILE *pSorted = NULL;
    esp_err_t Result = ESP_FAIL;
    b->View = View;
    b->KeyAt = sizeof(Header_t);
    if (fseek(b->pOut, (long)b->KeyAt, SEEK_SET) != 0 || !SortKeys(b, b->Songs, SongKey, &pSorted)) return ESP_FAIL;

    ViewHead_t *const v = &b->Header.View[View];
    if (fseek(b->pOut, (long)b->At, SEEK_SET) != 0) goto Exit;
    v->Order = b->At;
    KeyReader_t r = {pSorted, 0};
    size_t Used = 0;
    for (uint32_t k = 0; k < b->Songs; ++k)
    {
        const uint8_t *pKey = NextKey(b, &r);
        if (pKey == NULL) goto Exit;
        const uint32_t Song = Get32(pKey + kKeySize - 4);
        if (!AddItem(b, &Used, &Song, sizeof(Song))) goto Exit;
    }
    if (!Write(b, b->Small, Used)) goto Exit;
    v->Groups = b->At;
    if (kKeyParts[View].Group > 0 &&
        !WriteGroups(b, pSorted, kKeyParts[View].Group, kKeyParts[View].Album, &v->NumGroups)) goto Exit;
    v->Subs = b->At;
    if (kKeyParts[View].Album > 0 && !WriteGroups(b, pSorted, kKeyParts[View].Album, 0, &v->NumSubs)) goto Exit;
    Result = ESP_OK;
Exit:
    if (pSorted != NULL) fclose(pSorted);
    return Result;
}

// --- Artists by last name ---------------------------------------------------
// The names someone chose the order of, in MUSIC/artists.txt: lines as in the
// firmware's own list ("person: Kate Bush", "band: Pink Floyd").
#define CHOICES_PATH MUSIC_ROOT "/artists.txt"
#define CHOICES_TEMP MUSIC_ROOT "/.artists.tmp"

// A name on one line, without spaces around it.
static void TidyName(const char *pName, char *pOut, size_t Size)
{
    while (*pName != '\0' && (uint8_t)*pName <= ' ') ++pName;
    Id3_CopyUtf8(pOut, Size, pName);
    size_t n = 0;
    for (size_t k = 0; pOut[k] != '\0'; ++k)
    {
        if ((uint8_t)pOut[k] < ' ') pOut[k] = ' ';
        if (pOut[k] != ' ') n = k + 1;
    }
    pOut[n] = '\0';
}

static uint32_t NameHash(const char *pName)
{
    uint8_t Unused[4];
    char Name[kArtistSort_Size];
    TidyName(pName, Name, sizeof(Name));
    return TextKey(Name, Unused, sizeof(Unused));       // (without case, accents and "The")
}

static FILE *OpenChoices(void)
{
    FILE *pFile = fopen(CHOICES_PATH, "rb");
    if (pFile != NULL) return pFile;
    // Power lost while it was being replaced.
    return rename(CHOICES_TEMP, CHOICES_PATH) == 0 ? fopen(CHOICES_PATH, "rb") : NULL;
}

static esp_err_t LoadChoices(Builder_t *b, uint32_t *pSignature)
{
    enum { kStep = 32, kMax = 1024 };
    uint32_t h = ArtistSort_Version();
    FILE *pFile = OpenChoices();
    char *const pLine = b->Path;            // (long enough, and not in use yet)
    while (pFile != NULL && b->NumChoices < kMax && fgets(pLine, sizeof(b->Path), pFile) != NULL)
    {
        const char *pName;
        Choice_t c = {0};
        if (!ArtistSort_ParseLine(pLine, &pName, &c.Person)) continue;
        c.Name = NameHash(pName);
        if (b->NumChoices % kStep == 0)
        {
            Choice_t *p = realloc(b->pChoices, (b->NumChoices + kStep) * sizeof(Choice_t));
            if (p == NULL) { fclose(pFile); return ESP_ERR_NO_MEM; }
            b->pChoices = p;
        }
        b->pChoices[b->NumChoices++] = c;
        h = Hash(h, &c.Name, sizeof(c.Name));
        h = (h ^ c.Person) * 16777619u;
    }
    if (pFile != NULL) fclose(pFile);
    *pSignature = h;
    return ESP_OK;
}

// How the tags sort an artist, from a few of its songs. Uses *pSong; its
// artist is the artist's name afterwards.
static bool ReadSortTag(FILE *pFile, uint32_t Order, const Group_t *g, bool OnlyFirst, Song_t *pSong, char *pTag, size_t Size)
{
    enum { kLook = 4 };
    const uint32_t Last = g->Count > 0 ? g->Count - 1 : 0;
    pTag[0] = '\0';
    for (uint32_t k = 0; !OnlyFirst && k + 1 < kLook && k < Last && pTag[0] == '\0'; ++k)
    {
        uint32_t At;
        if (!ReadAt(pFile, Order + (g->First + Last - (uint32_t)((uint64_t)Last * k / kLook)) * 4, &At, sizeof(At)) ||
            !ReadSongAt(pFile, At, pSong)) return false;
        Id3_CopyUtf8(pTag, Size, pSong->p[kText_ArtistSort]);
    }
    if (!ReadSongAt(pFile, g->Song, pSong)) return false;
    if (pSong->p[kText_ArtistSort][0] != '\0') Id3_CopyUtf8(pTag, Size, pSong->p[kText_ArtistSort]);
    return true;
}

// The name an artist is sorted by. What was chosen counts most, then the tags,
// then the firmware's list and its guess.
static void SortName(const char *pName, const char *pTag, const Choice_t *pChoice, char *pOut, size_t Size)
{
    if (pChoice != NULL && !pChoice->Person) snprintf(pOut, Size, "%s", pName);
    else if (pChoice != NULL && (pTag[0] == '\0' || NameHash(pTag) == NameHash(pName)))
    {
        if (!ArtistSort_LastFirst(pName, pOut, Size)) snprintf(pOut, Size, "%s", pName);
    }
    else if (pTag[0] != '\0') snprintf(pOut, Size, "%s", pTag);
    else ArtistSort_Guess(pName, pOut, Size);
}

static bool ArtistKey(Builder_t *b, uint32_t k, uint8_t *pKey)
{
    const ViewHead_t *v = &b->Header.View[kLibView_Artists];
    Group_t g;
    char Tag[64], Sort[kArtistSort_Size];
    if (!ReadAt(b->pOut, v->Groups + k * (uint32_t)sizeof(g), &g, sizeof(g)) ||
        !ReadSortTag(b->pOut, v->Order, &g, !b->SortTags, &b->New, Tag, sizeof(Tag))) return false;
    const char *const pName = b->New.p[kText_Artist];
    const Choice_t *pChoice = NULL;
    const uint32_t Name = NameHash(pName);
    for (size_t c = 0; c < b->NumChoices; ++c) if (b->pChoices[c].Name == Name) pChoice = &b->pChoices[c];
    SortName(pName, Tag, pChoice, Sort, sizeof(Sort));
    (void)TextKey(Sort, pKey, kKeySize - 8);
    Put32(pKey + kKeySize - 8, FirstLetter(Sort));
    Put32(pKey + kKeySize - 4, k);
    return true;
}

// The artists' groups once more, in the order of the names they're sorted by.
static esp_err_t SortArtists(Builder_t *b)
{
    ViewHead_t *const v = &b->Header.View[kLibView_Artists];
    FILE *pSorted = NULL;
    if (!SortKeys(b, v->NumGroups, ArtistKey, &pSorted)) return ESP_FAIL;
    const uint32_t Groups = b->At;
    KeyReader_t r = {pSorted, 0};
    size_t Used = 0;
    bool Ok = true;
    for (uint32_t k = 0; Ok && k < v->NumGroups; ++k)
    {
        Group_t g;
        const uint8_t *pKey = NextKey(b, &r);
        Ok = pKey != NULL && ReadAt(b->pOut, v->Groups + Get32(pKey + kKeySize - 4) * (uint32_t)sizeof(g), &g, sizeof(g));
        if (!Ok) break;
        g.Letter = Get32(pKey + kKeySize - 8);
        // (AddItem writes where the file is, and reading moved it.)
        if (Used + sizeof(g) > sizeof(b->Small)) Ok = fseek(b->pOut, (long)b->At, SEEK_SET) == 0;
        Ok = Ok && AddItem(b, &Used, &g, sizeof(g));
    }
    Ok = Ok && fseek(b->pOut, (long)b->At, SEEK_SET) == 0 && Write(b, b->Small, Used);
    if (pSorted != NULL) fclose(pSorted);
    v->Groups = Groups;
    return Ok ? ESP_OK : ESP_FAIL;
}

static void RemoveTemps(void)
{
    char Path[sizeof(MUSIC_ROOT) + 24];
    for (int k = 0; k < 2; ++k)
    {
        TempPath(k, Path, sizeof(Path));
        (void)unlink(Path);
    }
}

// Writes a new index into Slot. Old: the one before (-1: none).
static esp_err_t BuildIndex(Builder_t *b, int Slot, int Old, uint32_t Sequence, uint32_t Names)
{
    char Path[sizeof(MUSIC_ROOT) + 24];
    Header_t *const h = &b->Header;
    const uint64_t Signature = b->Signature;
    esp_err_t Result = ESP_FAIL;
    errno = 0;

    // As much RAM as can be spared, in one piece. Taken first: without it,
    // reading all the tags would be for nothing.
    const size_t Free = heap_caps_get_free_size(MALLOC_CAP_8BIT), Largest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    size_t Bytes = Free > kSortReserve ? Free - kSortReserve : 0;
    if (Bytes > Largest) Bytes = Largest;
    if (Bytes > kSortMax) Bytes = kSortMax;
    b->pKeys = Bytes >= kSortMin ? malloc(Bytes) : NULL;
    if (b->pKeys == NULL)
    {
        printf("LIBRARY no memory to sort: free=%u largest=%u\n", (unsigned)Free, (unsigned)Largest);
        return ESP_ERR_NO_MEM;
    }
    b->MaxKeys = Bytes / kKeySize;

    if (Old >= 0)
    {
        SlotPath(Old, Path, sizeof(Path));
        b->pOld = fopen(Path, "rb");
        if (b->pOld != NULL && ReadHeader(b->pOld, h)) { b->OldAt = sizeof(Header_t); b->OldLeft = h->Songs; }
    }
    memset(h, 0, sizeof(*h));
    SlotPath(Slot, Path, sizeof(Path));
    b->pOut = fopen(Path, "w+b");
    if (b->pOut == NULL) goto Exit;
    (void)setvbuf(b->pOut, b->OutBuffer, _IOFBF, sizeof(b->OutBuffer));
    if (!Write(b, h, sizeof(*h))) goto Exit;

    Done = 0;
    Total = b->Songs;
    State = kLibrary_Reading;
    Result = Walk(b, AddSong);
    if (b->pOld != NULL) { fclose(b->pOld); b->pOld = NULL; }
    if (Result != ESP_OK) goto Exit;

    Done = 0;
    Total = kNumLibViews;
    State = kLibrary_Sorting;
    for (int View = 0; View < kNumLibViews && Result == ESP_OK; ++View)
    {
        if (b->Songs > 0) Result = MakeView(b, (LibraryView_t)View);
        if (b->Songs > 0 && Result == ESP_OK && View == kLibView_Artists) Result = SortArtists(b);
        Done = (uint32_t)View + 1;
    }
    if (Result != ESP_OK) goto Exit;

    // Everything is on the card before the header makes it count.
    Result = ESP_FAIL;
    if (fflush(b->pOut) != 0 || fsync(fileno(b->pOut)) != 0) goto Exit;
    memcpy(h->Magic, INDEX_MAGIC, sizeof(h->Magic));
    h->Sequence = Sequence;
    h->Songs = b->Songs;
    h->Signature = Signature;
    h->NamesSignature = Names;
    h->Check = Hash(HASH_START, h, offsetof(Header_t, Check));
    if (fseek(b->pOut, 0, SEEK_SET) != 0 || fwrite(h, 1, sizeof(*h), b->pOut) != sizeof(*h)) goto Exit;
    Result = ESP_OK;
Exit:
    if (b->pOld != NULL) { fclose(b->pOld); b->pOld = NULL; }
    if (b->pOut != NULL && fclose(b->pOut) != 0 && Result == ESP_OK) Result = ESP_FAIL;
    b->pOut = NULL;
    if (Result == ESP_FAIL && errno == ENOSPC) Result = ESP_ERR_INVALID_SIZE;       // the card is full
    free(b->pKeys);
    b->pKeys = NULL;
    RemoveTemps();
    if (Result != ESP_OK) (void)unlink(Path);
    return Result;
}

static esp_err_t Update(Builder_t *b, const sdmmc_card_t *pCard)
{
    const int64_t Start_us = esp_timer_get_time();
    snprintf(b->Drive, sizeof(b->Drive), "%c:", '0' + ff_diskio_get_pdrv_card(pCard));
    b->Signature = 14695981039346656037ull;
    esp_err_t Result = Walk(b, SignSong);
    if (Result != ESP_OK) return Result;
    const uint32_t Check_ms = (uint32_t)((esp_timer_get_time() - Start_us) / 1000);
    if (b->Songs == 0)
    {
        CurrentSlot = -1;
        return ESP_OK;
    }

    uint32_t Names;
    Result = LoadChoices(b, &Names);
    if (Result != ESP_OK) return Result;

    // The newest index on the card.
    int Newest = -1;
    uint32_t Sequence = 0, OldNames = 0;
    uint64_t Signature = 0;
    char Path[sizeof(MUSIC_ROOT) + 24];
    for (int Slot = 0; Slot < kSlots; ++Slot)
    {
        SlotPath(Slot, Path, sizeof(Path));
        FILE *pFile = fopen(Path, "rb");
        if (pFile == NULL) continue;
        if (ReadHeader(pFile, &b->Header) && (Newest < 0 || b->Header.Sequence > Sequence))
        {
            Newest = Slot;
            Sequence = b->Header.Sequence;
            Signature = b->Header.Signature;
            OldNames = b->Header.NamesSignature;
        }
        fclose(pFile);
    }
    const bool SameSongs = Newest >= 0 && Signature == b->Signature;
    if (SameSongs && OldNames == Names)
    {
        CurrentSlot = Newest;
        printf("LIBRARY up to date: %lu songs, checked in %lu ms\n", (unsigned long)b->Songs, (unsigned long)Check_ms);
        return ESP_OK;
    }

    int Slot = 0;
    while (Slot == Newest || Slot == QueueSlot) ++Slot;     // at most two are taken
    Result = BuildIndex(b, Slot, Newest, Sequence + 1, Names);
    printf("LIBRARY %s: %lu songs (%lu unchanged), check %lu ms, all %lu ms\n",
           Result == ESP_OK ? "built" : esp_err_to_name(Result), (unsigned long)b->Songs, (unsigned long)b->Reused,
           (unsigned long)Check_ms, (unsigned long)((esp_timer_get_time() - Start_us) / 1000));
    if (Result == ESP_ERR_NO_MEM && SameSongs)
    {
        // Only the order of some artists is old: better than no lists at all.
        CurrentSlot = Newest;
        b->Late = true;
        return ESP_OK;
    }
    if (Result != ESP_OK) return Result;
    CurrentSlot = Slot;
    for (int k = 0; k < kSlots; ++k)
    {
        if (k == Slot || k == QueueSlot) continue;
        SlotPath(k, Path, sizeof(Path));
        (void)unlink(Path);
    }
    return ESP_OK;
}

static void UpdateTask(void *pArg)
{
    (void)pArg;
    sdmmc_card_t *pCard = NULL;
    bool Again, Late;
    do
    {
        Late = false;
        State = kLibrary_Checking;
        esp_err_t Result = SDCard_Mount(&pCard);
        if (Result == ESP_OK)
        {
            Builder_t *b = calloc(1, sizeof(Builder_t));
            Result = b != NULL ? Update(b, pCard) : ESP_ERR_NO_MEM;
            if (b != NULL)
            {
                Late = b->Late;
                free(b->pChoices);
            }
            free(b);
            (void)SDCard_Unmount(pCard);
        }
        portENTER_CRITICAL(&StateLock);
        Again = Changed && Result == ESP_OK;
        Changed = false;
        if (!Again)
        {
            LastError = Result;
            Checked = Result == ESP_OK && !Late;
            State = Result != ESP_OK ? kLibrary_Failed : CurrentSlot < 0 ? kLibrary_Empty : kLibrary_Ready;
            Running = false;
        }
        portEXIT_CRITICAL(&StateLock);
    } while (Again);
    printf("LIBRARY task done: stack left=%u free=%u\n", (unsigned)uxTaskGetStackHighWaterMark(NULL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT));
    vTaskDelete(NULL);
}

static void StartUpdate(void)
{
    portENTER_CRITICAL(&StateLock);
    const bool Start = !Running;
    if (Start)
    {
        Running = true;
        Changed = false;
        State = kLibrary_Checking;
        Done = Total = 0;
    }
    portEXIT_CRITICAL(&StateLock);
    if (!Start) return;
    if (xTaskCreate(UpdateTask, "library", kTaskStack, NULL, kTaskPriority, NULL) == pdPASS) return;
    LastError = ESP_ERR_NO_MEM;
    State = kLibrary_Failed;
    Running = false;
}

void Library_Invalidate(void)
{
    portENTER_CRITICAL(&StateLock);
    Checked = false;
    if (Running) Changed = true;
    portEXIT_CRITICAL(&StateLock);
}

// Tells titles apart for the quiz: without what's in brackets after the name,
// or a version after a dash ("Yesterday - Remastered 2009").
static uint32_t TitleId(const char *pTitle)
{
    static const char *const kVersions[] = {"remaster", "live", "version", "mix", "edit", "mono", "stereo", "demo",
                                            "acoustic", "bonus", "single", "instrumental", "take", "feat"};
    char Name[96];
    snprintf(Name, sizeof(Name), "%s", pTitle);
    for (char *p = Name + 1; Name[0] != '\0' && *p != '\0'; ++p)
    {
        if (p[-1] != ' ') continue;
        bool Cut = *p == '(' || *p == '[';
        if (p[0] == '-' && p[1] == ' ')
            for (size_t k = 0; k < sizeof(kVersions) / sizeof(kVersions[0]) && !Cut; ++k)
                for (const char *q = p + 2; *q != '\0' && !Cut; ++q)
                    Cut = strncasecmp(q, kVersions[k], strlen(kVersions[k])) == 0;
        if (!Cut) continue;
        p[-1] = '\0';
        break;
    }
    // Letters and digits only: "Don't Stop!" is "Dont stop".
    char *pOut = Name;
    for (const char *p = Name; *p != '\0'; ++p)
        if ((*p & 0x80) != 0 || isalnum((unsigned char)*p)) *pOut++ = *p;
    if (pOut == Name) snprintf(Name, sizeof(Name), "%s", pTitle);       // ("???")
    else *pOut = '\0';
    uint8_t Unused[4];
    return TextKey(Name, Unused, sizeof(Unused));
}

// ---------------------------------------------------------------------------
// The menu's side (menu task only)
// ---------------------------------------------------------------------------
enum { kLevel_Groups, kLevel_Albums, kLevel_Songs };

static struct {
    LibraryView_t View;
    int Level;
    size_t GroupRow, AlbumRow;          // chosen on the way here
    Group_t Group;
    uint32_t First, Count;              // songs shown, in the view's order
    bool OneAlbum;                      // the albums were skipped
} Nav;

typedef struct {
    sdmmc_card_t *pCard;
    FILE *pFile;
    int Slot;
    Header_t Header;
    Song_t Song;
    struct { size_t Index; uint32_t Songs; char Name[kRowName]; } Rows[kRowCache];
} Reader_t;
static Reader_t *Reader;                // while a list is on screen

void Library_Release(void)
{
    if (Reader == NULL) return;
    if (Reader->pFile != NULL) fclose(Reader->pFile);
    if (Reader->pCard != NULL) (void)SDCard_Unmount(Reader->pCard);
    free(Reader);
    Reader = NULL;
}

static void ForgetRows(void)
{
    for (size_t k = 0; Reader != NULL && k < kRowCache; ++k) Reader->Rows[k].Index = SIZE_MAX;
}

static bool OpenReader(void)
{
    if (Reader != NULL) return true;
    if (State != kLibrary_Ready || CurrentSlot < 0) return false;
    if ((Reader = calloc(1, sizeof(Reader_t))) == NULL) return false;
    char Path[sizeof(MUSIC_ROOT) + 24];
    SlotPath(CurrentSlot, Path, sizeof(Path));
    Reader->Slot = CurrentSlot;
    if (SDCard_Mount(&Reader->pCard) == ESP_OK && (Reader->pFile = fopen(Path, "rb")) != NULL &&
        ReadHeader(Reader->pFile, &Reader->Header))
    {
        ForgetRows();
        return true;
    }
    Library_Release();
    return false;
}

void Library_Open(LibraryView_t View)
{
    Library_Release();
    memset(&Nav, 0, sizeof(Nav));
    Nav.View = View;
    Nav.Level = View == kLibView_Songs ? kLevel_Songs : kLevel_Groups;
    if (!Checked) StartUpdate();
}

LibraryState_t Library_GetState(uint32_t *pDone, uint32_t *pTotal, esp_err_t *pError)
{
    *pDone = Done;
    *pTotal = Total;
    *pError = LastError;
    return State;
}

size_t Library_Count(void)
{
    if (!OpenReader()) return 0;
    if (Nav.Level == kLevel_Groups) return Reader->Header.View[Nav.View].NumGroups;
    if (Nav.Level == kLevel_Albums) return Nav.Group.NumSubs + 1;
    return Nav.View == kLibView_Songs ? Reader->Header.Songs : Nav.Count;
}

bool Library_IsSongList(void) { return Nav.Level == kLevel_Songs; }

static bool ReadGroup(uint32_t Table, size_t Index, Group_t *pGroup)
{
    return ReadAt(Reader->pFile, Table + (uint32_t)(Index * sizeof(Group_t)), pGroup, sizeof(*pGroup));
}

// The group or album in a row (not "All Songs").
static bool RowGroup(size_t Index, Group_t *pGroup)
{
    const ViewHead_t *v = &Reader->Header.View[Nav.View];
    return Nav.Level == kLevel_Groups ? ReadGroup(v->Groups, Index, pGroup)
                                      : ReadGroup(v->Subs, Nav.Group.FirstSub + Index - 1, pGroup);
}

// Reads a row's song, or its group's first song, into Reader->Song.
static bool RowSong(size_t Index, uint32_t *pSongs)
{
    uint32_t At;
    if (Nav.Level == kLevel_Songs)
    {
        *pSongs = 0;
        if (!ReadAt(Reader->pFile, Reader->Header.View[Nav.View].Order + (uint32_t)(Nav.First + Index) * 4, &At, sizeof(At)))
            return false;
    }
    else
    {
        Group_t g;
        if (!RowGroup(Index, &g)) return false;
        At = g.Song;
        *pSongs = g.Count;
    }
    return ReadSongAt(Reader->pFile, At, &Reader->Song);
}

static bool IsAllSongs(size_t Index) { return Nav.Level == kLevel_Albums && Index == 0; }

// The name in Reader->Song that a row of this list shows ("": it has none).
static const char *NameOf(int Level, char *pYear, size_t YearSize)
{
    const Song_t *s = &Reader->Song;
    if (Level == kLevel_Songs) return s->p[kText_Title];
    if (Level == kLevel_Albums) return s->p[kText_Album];
    switch (Nav.View)
    {
        case kLibView_Artists: return s->p[kText_Artist];
        case kLibView_Genres:  return s->p[kText_Genre];
        case kLibView_Years:
            snprintf(pYear, YearSize, "%u", s->H.Year);
            return s->H.Year != 0 ? pYear : "";
        default:               return s->p[kText_Album];
    }
}

static const char *Unnamed(int Level)
{
    if (Level == kLevel_Albums) return Tr("No album");
    return Nav.View == kLibView_Artists ? Tr("No artist") : Nav.View == kLibView_Genres ? Tr("No genre") :
           Nav.View == kLibView_Years ? Tr("No year") : Tr("No album");
}

bool Library_Row(size_t Index, char *pName, size_t NameSize, uint32_t *pSongs)
{
    pName[0] = '\0';
    *pSongs = 0;
    if (!OpenReader()) return false;
    if (IsAllSongs(Index))
    {
        snprintf(pName, NameSize, "%s", Tr("All Songs"));
        *pSongs = Nav.Group.Count;
        return true;
    }
    __typeof__(&Reader->Rows[0]) pRow = &Reader->Rows[Index % kRowCache];
    if (pRow->Index != Index)
    {
        char Year[8];
        pRow->Index = SIZE_MAX;
        if (!RowSong(Index, &pRow->Songs)) return false;
        const char *pText = NameOf(Nav.Level, Year, sizeof(Year));
        Id3_CopyUtf8(pRow->Name, sizeof(pRow->Name), pText[0] != '\0' ? pText : Unnamed(Nav.Level));
        pRow->Index = Index;
    }
    Id3_CopyUtf8(pName, NameSize, pRow->Name);
    *pSongs = pRow->Songs;
    return true;
}

void Library_Artist(size_t Index, char *pName, size_t NameSize)
{
    pName[0] = '\0';
    if (IsAllSongs(Index) || !OpenReader()) return;
    if (Nav.Level == kLevel_Songs)
    {
        uint32_t Songs;
        if (Nav.View != kLibView_Artists && RowSong(Index, &Songs)) Id3_CopyUtf8(pName, NameSize, Reader->Song.p[kText_Artist]);
        return;
    }
    const bool Albums = Nav.Level == kLevel_Albums ? Nav.View != kLibView_Artists : Nav.View == kLibView_Albums;
    Group_t g;
    if (!Albums || !RowGroup(Index, &g) || !ReadSongAt(Reader->pFile, g.Song, &Reader->Song) ||
        Reader->Song.p[kText_Album][0] == '\0') return;
    Id3_CopyUtf8(pName, NameSize, Reader->Song.p[kText_Artist]);
    // An album of several artists: none of them (the last song's is another).
    uint32_t At;
    if (!ReadAt(Reader->pFile, Reader->Header.View[Nav.View].Order + (g.First + g.Count - 1) * 4, &At, sizeof(At)) ||
        !ReadSongAt(Reader->pFile, At, &Reader->Song) || strncmp(pName, Reader->Song.p[kText_Artist], strlen(pName)) != 0)
        pName[0] = '\0';
}

esp_err_t Library_Enter(size_t Index)
{
    if (!OpenReader()) return ESP_FAIL;
    if (Nav.Level == kLevel_Songs || Index >= Library_Count()) return ESP_ERR_INVALID_ARG;
    Group_t g = Nav.Group;                  // (All Songs)
    if (!IsAllSongs(Index) && !RowGroup(Index, &g)) return ESP_FAIL;
    if (Nav.Level == kLevel_Groups)
    {
        Nav.GroupRow = Index;
        Nav.Group = g;
        Nav.OneAlbum = g.NumSubs <= 1;
        Nav.Level = Nav.OneAlbum ? kLevel_Songs : kLevel_Albums;
    }
    else
    {
        Nav.AlbumRow = Index;
        Nav.Level = kLevel_Songs;
    }
    Nav.First = g.First;
    Nav.Count = g.Count;
    ForgetRows();
    return ESP_OK;
}

bool Library_Back(size_t *pSelected)
{
    if (Nav.Level == kLevel_Groups || Nav.View == kLibView_Songs) return false;
    const bool ToAlbums = Nav.Level == kLevel_Songs && !Nav.OneAlbum;
    *pSelected = ToAlbums ? Nav.AlbumRow : Nav.GroupRow;
    Nav.Level = ToAlbums ? kLevel_Albums : kLevel_Groups;
    Nav.First = 0;
    ForgetRows();
    return true;
}

bool Library_CanSwapName(void) { return Nav.View == kLibView_Artists && Nav.Level == kLevel_Groups; }

// Replaces the line for pName in MUSIC/artists.txt, or adds one. *pChoice: the
// last one for it so far. With Write false, only looks it up.
static esp_err_t ChooseName(const char *pName, bool Write, bool Person, Choice_t *pChoice, bool *pFound)
{
    const uint32_t Name = NameHash(pName);
    char Line[160], Copy[160];
    FILE *pIn = OpenChoices(), *pOut = Write ? fopen(CHOICES_TEMP, "wb") : NULL;
    if (Write && pOut == NULL) { if (pIn != NULL) fclose(pIn); return ESP_FAIL; }
    bool Ok = true, LineEnd = true;
    *pFound = false;
    if (Write && pIn == NULL)
        Ok = fprintf(pOut, "# Artists by last name (person) or as they are (band). START in the list of artists changes it.\n") > 0;
    while (Ok && pIn != NULL && fgets(Line, sizeof(Line), pIn) != NULL)
    {
        const char *p;
        bool IsPerson;
        snprintf(Copy, sizeof(Copy), "%s", Line);
        if (LineEnd && ArtistSort_ParseLine(Copy, &p, &IsPerson) && NameHash(p) == Name)
        {
            *pFound = true;
            *pChoice = (Choice_t){Name, IsPerson};
            continue;
        }
        if (!Write) continue;
        LineEnd = strchr(Line, '\n') != NULL;
        Ok = fprintf(pOut, "%s", Line) >= 0;
    }
    if (pIn != NULL) { Ok = Ok && !ferror(pIn); fclose(pIn); }
    if (!Write) return Ok ? ESP_OK : ESP_FAIL;
    Ok = Ok && fprintf(pOut, "%s%s: %s\n", LineEnd ? "" : "\n", Person ? "person" : "band", pName) > 0;
    Ok = Ok && fflush(pOut) == 0 && fsync(fileno(pOut)) == 0;
    Ok = fclose(pOut) == 0 && Ok;
    if (!Ok) { (void)unlink(CHOICES_TEMP); return ESP_FAIL; }
    (void)unlink(CHOICES_PATH);
    return rename(CHOICES_TEMP, CHOICES_PATH) == 0 ? ESP_OK : ESP_FAIL;
}

esp_err_t Library_SwapName(size_t Index, char *pSort, size_t SortSize)
{
    Group_t g;
    char Name[64], Tag[64], Now[kArtistSort_Size], Other[kArtistSort_Size];
    pSort[0] = '\0';
    if (!Library_CanSwapName() || !OpenReader() || Index >= Library_Count()) return ESP_ERR_INVALID_ARG;
    if (!RowGroup(Index, &g) || !ReadSortTag(Reader->pFile, Reader->Header.View[kLibView_Artists].Order, &g, false,
                                             &Reader->Song, Tag, sizeof(Tag))) return ESP_FAIL;
    TidyName(Reader->Song.p[kText_Artist], Name, sizeof(Name));
    if (Name[0] == '\0') return ESP_ERR_NOT_SUPPORTED;
    Choice_t Choice;
    bool Found;
    esp_err_t Result = ChooseName(Name, false, false, &Choice, &Found);
    if (Result != ESP_OK) return Result;
    SortName(Name, Tag, Found ? &Choice : NULL, Now, sizeof(Now));
    const bool Person = NameHash(Now) == NameHash(Name);        // as it is now: by last name next
    const Choice_t New = {0, Person};
    SortName(Name, Tag, &New, Other, sizeof(Other));
    if (NameHash(Other) == NameHash(Now)) return ESP_ERR_NOT_SUPPORTED;
    Result = ChooseName(Name, true, Person, &Choice, &Found);
    if (Result != ESP_OK) return Result;
    Id3_CopyUtf8(pSort, SortSize, Other);
    Library_Invalidate();
    return ESP_OK;
}

static uint32_t RowLetter(size_t Index)
{
    char Year[8];
    uint32_t Songs;
    Group_t g;
    if (IsAllSongs(Index)) return 0;
    if (Library_CanSwapName()) return RowGroup(Index, &g) ? g.Letter : 0;
    return RowSong(Index, &Songs) ? FirstLetter(NameOf(Nav.Level, Year, sizeof(Year))) : 0;
}

// The first row whose letter is Letter or later.
static size_t FindLetter(uint32_t Letter, size_t Count)
{
    size_t Low = 0, High = Count;
    while (Low < High)
    {
        const size_t Mid = (Low + High) / 2;
        if (RowLetter(Mid) < Letter) Low = Mid + 1;
        else High = Mid;
    }
    return Low;
}

size_t Library_Jump(size_t Index, bool Forward)
{
    // (FindLetter is only past the end if the index is damaged.)
    const size_t Count = Library_Count();
    if (Count == 0) return 0;
    if (Index >= Count) Index = Count - 1;
    const bool Letters = Nav.Level == kLevel_Songs ? Nav.View == kLibView_Songs
                                                   : Nav.Level == kLevel_Albums || Nav.View != kLibView_Years;
    if (!Letters)
    {
        if (Forward) return Index + 1 == Count ? 0 : Index + kPageRows < Count ? Index + kPageRows : Count - 1;
        return Index == 0 ? Count - 1 : Index > kPageRows ? Index - kPageRows : 0;
    }
    const uint32_t Letter = RowLetter(Index);
    if (Forward)
    {
        const size_t Next = Letter == UINT32_MAX ? Count : FindLetter(Letter + 1, Count);
        return Next < Count ? Next : 0;
    }
    size_t First = FindLetter(Letter, Count);
    if (First >= Index) First = FindLetter(RowLetter(Index == 0 ? Count - 1 : Index - 1), Count);
    return First < Count ? First : Count - 1;
}

esp_err_t Library_GetQueue(size_t Index, LibraryQueue_t *pQueue, size_t *pStart, char *pSource, size_t SourceSize)
{
    if (!OpenReader() || Index >= Library_Count()) return ESP_FAIL;
    char Year[8];
    uint32_t First = Nav.First, Count = (uint32_t)Library_Count(), Songs;
    *pStart = Index;
    // The list's name: the album or group it belongs to, from any of its songs.
    const char *pName;
    int Level = Nav.Level;
    if (Nav.Level != kLevel_Songs)
    {
        Group_t g = Nav.Group;
        if (IsAllSongs(Index)) Level = kLevel_Groups;
        else if (!RowGroup(Index, &g)) return ESP_FAIL;
        First = g.First;
        Count = g.Count;
        *pStart = 0;
        if (!ReadSongAt(Reader->pFile, g.Song, &Reader->Song)) return ESP_FAIL;
    }
    else
    {
        if (!RowSong(Index, &Songs)) return ESP_FAIL;
        Level = !Nav.OneAlbum && Nav.AlbumRow > 0 && Nav.View != kLibView_Albums ? kLevel_Albums : kLevel_Groups;
        if (Level == kLevel_Groups && Nav.View != kLibView_Songs && !ReadSongAt(Reader->pFile, Nav.Group.Song, &Reader->Song))
            return ESP_FAIL;
    }
    if (Nav.View == kLibView_Songs) pName = "All songs";
    else
    {
        pName = NameOf(Level, Year, sizeof(Year));
        if (pName[0] == '\0') pName = Unnamed(Level);
    }
    Id3_CopyUtf8(pSource, SourceSize, pName);
    *pQueue = (LibraryQueue_t){(int8_t)Reader->Slot, Reader->Header.View[Nav.View].Order + First * 4, Count};
    return ESP_OK;
}

size_t Library_NumSongs(void)
{
    return OpenReader() ? Reader->Header.Songs : 0;
}

bool Library_SongAt(size_t Index, LibrarySong_t *pSong)
{
    if (!OpenReader() || Index >= Reader->Header.Songs) return false;
    uint32_t At;
    const uint32_t Order = Reader->Header.View[kLibView_Songs].Order + (uint32_t)Index * 4;
    if (!ReadAt(Reader->pFile, Order, &At, sizeof(At)) || !ReadSongAt(Reader->pFile, At, &Reader->Song)) return false;
    pSong->Queue = (LibraryQueue_t){(int8_t)Reader->Slot, Order, 1};
    pSong->TitleId = TitleId(Reader->Song.p[kText_Title]);
    Id3_CopyUtf8(pSong->Title, sizeof(pSong->Title), Reader->Song.p[kText_Title]);
    Id3_CopyUtf8(pSong->Artist, sizeof(pSong->Artist), Reader->Song.p[kText_Artist]);
    return true;
}

esp_err_t Library_SongPathAtRow(size_t Index, char *pPath, size_t PathSize)
{
    uint32_t Songs;
    if (Nav.Level != kLevel_Songs) return ESP_ERR_INVALID_ARG;
    if (!OpenReader() || !RowSong(Index, &Songs)) return ESP_FAIL;
    return snprintf(pPath, PathSize, MUSIC_ROOT "/%s", Reader->Song.p[kText_Path]) < (int)PathSize ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

// ---------------------------------------------------------------------------
// The player's side
// ---------------------------------------------------------------------------
void Library_SetQueueSlot(int Slot) { QueueSlot = Slot; }

bool Library_QueuePath(const LibraryQueue_t *pQueue, size_t Index, char *pPath, size_t PathSize)
{
    const size_t Root = sizeof(MUSIC_ROOT);         // with the slash
    pPath[0] = '\0';
    if (Index >= pQueue->Count || PathSize <= Root + 1) return false;
    char File[sizeof(MUSIC_ROOT) + 24];
    SlotPath(pQueue->Slot, File, sizeof(File));
    FILE *pFile = fopen(File, "rb");
    if (pFile == NULL) return false;
    uint32_t At;
    SongHead_t h;
    bool Ok = ReadAt(pFile, pQueue->Order + (uint32_t)Index * 4, &At, sizeof(At)) && ReadAt(pFile, At, &h, sizeof(h)) &&
              h.Size > sizeof(h);
    if (Ok)
    {
        // The path is the first of the strings.
        size_t n = h.Size - sizeof(h);
        if (n > PathSize - Root) n = PathSize - Root;
        memcpy(pPath, MUSIC_ROOT "/", Root);
        Ok = fread(pPath + Root, 1, n, pFile) == n && memchr(pPath + Root, '\0', n) != NULL;
    }
    fclose(pFile);
    if (!Ok) pPath[0] = '\0';
    return Ok;
}

// ---------------------------------------------------------------------------
static int LibraryCommand(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "check") == 0)
    {
        Library_Invalidate();
        printf("LIBRARY checks for changes when a list is opened next\n");
        return 0;
    }
    printf("LIBRARY state=%d done=%lu/%lu slot=%d queue=%d checked=%d error=%s\n", State, (unsigned long)Done,
           (unsigned long)Total, CurrentSlot, QueueSlot, Checked, esp_err_to_name(LastError));
    return 0;
}

esp_err_t Library_RegisterConsoleCommand(void)
{
    const esp_console_cmd_t Command = {
        .command = "library",
        .help = "Music by artist, album, genre and year: library [check]",
        .func = LibraryCommand,
    };
    return esp_console_cmd_register(&Command);
}
