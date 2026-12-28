// The library index (artists, albums, songs, genres, years): order, groups,
// updates after changes, a full card, little RAM, and a huge library.
#include <errno.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
unsigned uxTaskGetStackHighWaterMark(TaskHandle_t);
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef MUSIC_ROOT
#define MUSIC_ROOT "library-fixture"
#endif

// The card can fill up: writes fail once WritesLeft runs out.
static long WritesLeft = -1;
static size_t TestWrite(const void *p, size_t Size, size_t n, FILE *pFile)
{
    if (WritesLeft == 0) { errno = ENOSPC; return 0; }
    if (WritesLeft > 0) --WritesLeft;
    return fwrite(p, Size, n, pFile);
}
#define fwrite TestWrite
#include "../../main/library.c"
#undef fwrite

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

// --- The made-up card -------------------------------------------------------
typedef struct {
    const char *pFolder;        // "" or "A/B"
    const char *pName;
    const char *pTitle, *pArtist, *pAlbumArtist, *pAlbum, *pGenre;
    uint16_t Year, Track, Disc;
    uint32_t Size;
    const char *pSort;          // the artist's sort tag
} File_t;
typedef struct { char Path[200]; int First, Count; int Parent; } TestFolder_t;

static File_t *Files;
static int NumFiles, TagReads;
static TestFolder_t *Dirs;
static int NumDirs;
static size_t FreeRam = 100000;
static bool CardIn = true;

size_t heap_caps_get_free_size(unsigned Caps) { (void)Caps; return FreeRam; }
size_t heap_caps_get_largest_free_block(unsigned Caps) { (void)Caps; return FreeRam / 2; }
esp_err_t SDCard_Mount(sdmmc_card_t **ppCard) { static int Card; if (!CardIn) return ESP_ERR_NOT_FOUND; *ppCard = (sdmmc_card_t *)&Card; return ESP_OK; }
esp_err_t SDCard_Unmount(sdmmc_card_t *pCard) { (void)pCard; return ESP_OK; }

static int DirIndex(const char *pPath)
{
    for (int k = 0; k < NumDirs; ++k) if (strcmp(Dirs[k].Path, pPath) == 0) return k;
    return -1;
}
// Folders from the files, which are in folder order.
static int AddDir(const char *pPath)
{
    int k = DirIndex(pPath);
    if (k >= 0) return k;
    int Parent = -1;
    if (pPath[0] != '\0')
    {
        char Up[200];
        snprintf(Up, sizeof(Up), "%s", pPath);
        char *pSlash = strrchr(Up, '/');
        *(pSlash != NULL ? pSlash : Up) = '\0';
        Parent = AddDir(Up);
    }
    Dirs = realloc(Dirs, sizeof(*Dirs) * (size_t)(NumDirs + 1));
    memset(&Dirs[NumDirs], 0, sizeof(*Dirs));
    snprintf(Dirs[NumDirs].Path, sizeof(Dirs->Path), "%s", pPath);
    Dirs[NumDirs].Parent = Parent;
    return NumDirs++;
}
static void SetFiles(File_t *pFiles, int Count)
{
    Files = pFiles;
    NumFiles = Count;
    NumDirs = 0;
    (void)AddDir("");
    for (int k = 0; k < Count; ++k)
    {
        const int d = k > 0 && strcmp(pFiles[k].pFolder, pFiles[k - 1].pFolder) == 0 ? DirIndex(pFiles[k].pFolder) : AddDir(pFiles[k].pFolder);
        if (Dirs[d].Count++ == 0) Dirs[d].First = k;
    }
}
FRESULT f_opendir(FF_DIR *pDir, const char *pPath)
{
    CHECK(strncmp(pPath, "0:/MUSIC", 8) == 0);
    pPath += 8;
    if (*pPath == '/') ++pPath;
    pDir->Folder = DirIndex(pPath);
    pDir->Next = 0;
    return pDir->Folder >= 0 ? FR_OK : FR_NO_PATH;
}
FRESULT f_closedir(FF_DIR *pDir) { (void)pDir; return FR_OK; }
FRESULT f_readdir(FF_DIR *pDir, FILINFO *pInfo)
{
    const TestFolder_t *d = &Dirs[pDir->Folder];
    memset(pInfo, 0, sizeof(*pInfo));
    int n = pDir->Next++;
    if (n < d->Count)
    {
        const File_t *f = &Files[d->First + n];
        snprintf(pInfo->fname, sizeof(pInfo->fname), "%s", f->pName);
        pInfo->fsize = f->Size;
        pInfo->fdate = 0x5000;
        return FR_OK;
    }
    n -= d->Count;
    for (int k = pDir->Folder + 1; k < NumDirs; ++k)
    {
        if (Dirs[k].Parent != pDir->Folder || n-- != 0) continue;
        const char *pSlash = strrchr(Dirs[k].Path, '/');
        snprintf(pInfo->fname, sizeof(pInfo->fname), "%s", pSlash != NULL ? pSlash + 1 : Dirs[k].Path);
        pInfo->fattrib = AM_DIR;
        return FR_OK;
    }
    return FR_OK;
}

static void Copy(char *pOut, size_t Size, const char *p) { snprintf(pOut, Size, "%s", p != NULL ? p : ""); }
void Id3_CopyUtf8(char *pOut, size_t OutSize, const char *pIn) { snprintf(pOut, OutSize, "%s", pIn); }
bool Id3_ReadPath(const char *pPath, Id3Tags_t *t, bool Gain)
{
    (void)Gain;
    static int Next;            // songs are asked for in order
    memset(t, 0, sizeof(*t));
    ++TagReads;
    pPath += strlen(MUSIC_ROOT) + 1;
    for (int k = 0; k < NumFiles; ++k)
    {
        const int i = (Next + k) % NumFiles;
        const File_t *f = &Files[i];
        const size_t n = strlen(f->pFolder);
        if (strncmp(pPath, f->pFolder, n) != 0 || strcmp(pPath + n + (n > 0), f->pName) != 0) continue;
        Next = i + 1;
        Copy(t->Title, sizeof(t->Title), f->pTitle);
        Copy(t->Artist, sizeof(t->Artist), f->pArtist != NULL ? f->pArtist : f->pAlbumArtist);
        Copy(t->AlbumArtist, sizeof(t->AlbumArtist), f->pAlbumArtist);
        Copy(t->Album, sizeof(t->Album), f->pAlbum);
        Copy(t->Genre, sizeof(t->Genre), f->pGenre);
        Copy(t->ArtistSort, sizeof(t->ArtistSort), f->pSort);
        t->Year = f->Year; t->Track = f->Track; t->Disc = f->Disc;
        return f->pTitle != NULL;
    }
    CHECK(!"asked for a file that isn't there");
    return false;
}

// --- Checks -----------------------------------------------------------------
static LibraryState_t Open(LibraryView_t View)
{
    uint32_t d, t;
    esp_err_t e;
    Library_Open(View);
    return Library_GetState(&d, &t, &e);
}
static LibraryState_t OpenAgain(LibraryView_t View) { Library_Invalidate(); return Open(View); }

// The rows on screen as "name:songs|name:songs|".
static const char *Rows(void)
{
    static char Out[4000];
    size_t n = 0;
    const size_t Count = Library_Count();
    Out[0] = '\0';
    for (size_t k = 0; k < Count; ++k)
    {
        char Name[100];
        uint32_t Songs;
        CHECK(Library_Row(k, Name, sizeof(Name), &Songs));
        n += (size_t)snprintf(Out + n, sizeof(Out) - n, Library_IsSongList() ? "%s|" : "%s:%u|", Name, (unsigned)Songs);
    }
    return Out;
}
#define ROWS(Expected) do { const char *g = Rows(); if (strcmp(g, Expected) != 0) { \
    printf("FAILED line %d\n  got  %s\n  want %s\n", __LINE__, g, Expected); exit(1); } } while (0)

static uint8_t *ReadAll(int Slot, size_t *pSize)
{
    char Path[100];
    SlotPath(Slot, Path, sizeof(Path));
    FILE *f = fopen(Path, "rb");
    CHECK(f != NULL);
    uint8_t *p = malloc(30000000);
    *pSize = fread(p, 1, 30000000, f);
    fclose(f);
    return p;
}

static int ByFirst(const void *a, const void *b)
{
    const uint32_t x = ((const Group_t *)a)->First, y = ((const Group_t *)b)->First;
    return x < y ? -1 : x > y;
}

// Everything the index promises, for any library.
static void CheckIndex(int Expected)
{
    size_t Size;
    uint8_t *const p = ReadAll(CurrentSlot, &Size);
    const Header_t *h = (const Header_t *)p;
    CHECK(h->Songs == (uint32_t)Expected);
    static uint8_t Seen[30000000 / 16];
    for (int v = 0; v < kNumLibViews; ++v)
    {
        const ViewHead_t *w = &h->View[v];
        const uint32_t *pOrder = (const uint32_t *)(p + w->Order);
        uint8_t Last[kKeySize] = {0}, Key[kKeySize];
        memset(Seen, 0, sizeof(Seen));
        // Artists are listed by last name: here in the order of their songs.
        if (v == kLibView_Artists)
        {
            Group_t *a = (Group_t *)(p + w->Groups);
            for (uint32_t k = 1; k < w->NumGroups; ++k) CHECK(a[k - 1].Letter <= a[k].Letter);
            qsort(a, w->NumGroups, sizeof(*a), ByFirst);
        }
        const Group_t *g = (const Group_t *)(p + w->Groups), *s = (const Group_t *)(p + w->Subs);
        uint32_t InGroup = 0, InSub = 0, Group = 0, Sub = 0;
        for (uint32_t k = 0; k < h->Songs; ++k)
        {
            static Song_t Song;
            const uint8_t *q = p + pOrder[k];
            memcpy(&Song.H, q, sizeof(Song.H));
            memcpy(Song.Text, q + sizeof(Song.H), Song.H.Size - sizeof(Song.H));
            const char *t = Song.Text;
            for (int i = 0; i < kNumTexts; ++i) { Song.p[i] = t; t += strlen(t) + 1; }
            CHECK((size_t)(t - Song.Text) == Song.H.Size - sizeof(Song.H));
            CHECK(!Seen[pOrder[k] / 16]);           // every song once (they're longer than 16 bytes)
            Seen[pOrder[k] / 16] = 1;
            MakeKey((LibraryView_t)v, &Song, pOrder[k], Key);
            CHECK(memcmp(Last, Key, kKeySize) < 0);
            if (kKeyParts[v].Group > 0)
            {
                if (k == 0 || memcmp(Last, Key, kKeyParts[v].Group) != 0)
                {
                    if (k > 0) { CHECK(g[Group].Count == InGroup); ++Group; }
                    CHECK(g[Group].First == k && g[Group].Song == pOrder[k]);
                    InGroup = 0;
                }
                ++InGroup;
            }
            if (kKeyParts[v].Album > 0)
            {
                if (k == 0 || memcmp(Last, Key, kKeyParts[v].Album) != 0)
                {
                    if (k > 0) { CHECK(s[Sub].Count == InSub); ++Sub; }
                    CHECK(s[Sub].First == k && s[Sub].Song == pOrder[k]);
                    CHECK(Sub >= g[Group].FirstSub && Sub < g[Group].FirstSub + g[Group].NumSubs);
                    InSub = 0;
                }
                ++InSub;
            }
            memcpy(Last, Key, kKeySize);
        }
        if (kKeyParts[v].Group > 0) CHECK(w->NumGroups == Group + 1 && g[Group].Count == InGroup);
        if (kKeyParts[v].Album > 0) CHECK(w->NumSubs == Sub + 1 && s[Sub].Count == InSub);
    }
    free(p);
}

static File_t Small[] = {
    {"", "loose.mp3", NULL, NULL, NULL, NULL, NULL, 0, 0, 0, 10},
    {"", "._loose.mp3", "Hidden", NULL, NULL, NULL, NULL, 0, 0, 0, 10},
    {"", "cover.jpg", NULL, NULL, NULL, NULL, NULL, 0, 0, 0, 10},
    {"Beatles", "10.mp3", "Here Comes the Sun", "The Beatles", NULL, "Abbey Road", "Rock", 1969, 7, 0, 10},
    {"Beatles", "1.mp3", "Come Together", "The Beatles", NULL, "Abbey Road", "Rock", 1969, 1, 0, 10},
    {"Beatles", "2.mp3", "Help!", "Beatles", NULL, "Help!", "Rock", 1965, 1, 0, 10},
    {"TWICE/Formula/CD 1", "2.mp3", "Scientist", "TWICE", "TWICE", "Formula of Love: O+T=<3", "K-Pop", 2021, 2, 1, 10},
    {"TWICE/Formula/CD 1", "10.mp3", "Real You", "TWICE feat. X", "TWICE", "Formula of Love: O+T=<3", "K-Pop", 2021, 10, 1, 10},
    {"TWICE/Formula/CD 2", "1.mp3", "The Feels", "TWICE", "TWICE", "Formula of Love: O+T=<3", "K-Pop", 2021, 1, 2, 10},
    {"Hits A", "1.mp3", "2 Become 1", "Spice Girls", NULL, "Greatest Hits", "Pop", 2007, 1, 0, 10},
    {"Hits B", "1.mp3", "10 Years", "Élan", NULL, "Greatest Hits", "Pop", 2007, 1, 0, 10},
    {"Mix", "a.mp3", "Ｚebra", "夜", "Various Artists", "Mix", "pop", 0, 1, 0, 10},
    {"Mix", "b.mp3", "...Baby One More Time", "Britney", "Various Artists", "Mix", NULL, 0, 2, 0, 10},
};
enum { kSmallSongs = 11 };

static size_t RowNamed(const char *pName)
{
    char Name[100];
    uint32_t Songs;
    for (size_t k = 0; k < Library_Count(); ++k)
        if (Library_Row(k, Name, sizeof(Name), &Songs) && strcmp(Name, pName) == 0) return k;
    printf("no row %s in %s\n", pName, Rows());
    exit(1);
}

static const char *QueueSongs(const LibraryQueue_t *q)
{
    static char Out[2000];
    size_t n = 0;
    Out[0] = '\0';
    for (size_t k = 0; k < q->Count; ++k)
    {
        char Path[300];
        CHECK(Library_QueuePath(q, k, Path, sizeof(Path)));
        n += (size_t)snprintf(Out + n, sizeof(Out) - n, "%s|", Path + strlen(MUSIC_ROOT) + 1);
    }
    return Out;
}

static void TestSmall(void)
{
    char Text[100], Path[300];
    LibraryQueue_t q;
    size_t Start, Row;
    SetFiles(Small, sizeof(Small) / sizeof(Small[0]));
    CHECK(Open(kLibView_Artists) == kLibrary_Ready && TagReads == kSmallSongs);
    CheckIndex(kSmallSongs);
    ROWS("The Beatles:3|Britney:1|Élan:1|Spice Girls:1|TWICE:3|夜:1|No artist:1|");
    CHECK(Library_CanSwapName());

    // An artist with two albums; back to the same rows.
    CHECK(Library_Enter(0) == ESP_OK);
    ROWS("All Songs:3|Abbey Road:2|Help!:1|");
    CHECK(Library_GetQueue(0, &q, &Start, Text, sizeof(Text)) == ESP_OK && Start == 0 && strcmp(Text, "The Beatles") == 0);
    CHECK(strcmp(QueueSongs(&q), "Beatles/1.mp3|Beatles/10.mp3|Beatles/2.mp3|") == 0);
    CHECK(Library_Enter(1) == ESP_OK);
    ROWS("Come Together|Here Comes the Sun|");
    CHECK(Library_GetQueue(1, &q, &Start, Text, sizeof(Text)) == ESP_OK && Start == 1 && strcmp(Text, "Abbey Road") == 0 && q.Count == 2);
    CHECK(Library_SongPathAtRow(1, Path, sizeof(Path)) == ESP_OK && strcmp(Path, MUSIC_ROOT "/Beatles/10.mp3") == 0);
    CHECK(Library_Back(&Row) && Row == 1);
    ROWS("All Songs:3|Abbey Road:2|Help!:1|");
    CHECK(Library_Enter(0) == ESP_OK);
    CHECK(Library_GetQueue(2, &q, &Start, Text, sizeof(Text)) == ESP_OK && q.Count == 3 && strcmp(Text, "The Beatles") == 0);
    CHECK(Library_Back(&Row) && Row == 0 && Library_Back(&Row) && Row == 0 && !Library_Back(&Row));

    // One album: straight to its songs, discs in order, and back.
    Row = RowNamed("TWICE");
    CHECK(Library_Enter(Row) == ESP_OK && Library_IsSongList());
    ROWS("Scientist|Real You|The Feels|");
    CHECK(Library_Back(&Start) && Start == Row && !Library_IsSongList());

    // Closing the menu keeps the place.
    CHECK(Library_Enter(0) == ESP_OK && Library_Enter(2) == ESP_OK);
    Library_Release();
    ROWS("Help!|");

    CHECK(Open(kLibView_Albums) == kLibrary_Ready);
    ROWS("Abbey Road:2|Formula of Love: O+T=<3:3|Greatest Hits:1|Greatest Hits:1|Help!:1|Mix:2|No album:1|");
    Library_Artist(0, Text, sizeof(Text)); CHECK(strcmp(Text, "The Beatles") == 0);
    Library_Artist(5, Text, sizeof(Text)); CHECK(Text[0] == '\0');       // several
    Library_Artist(6, Text, sizeof(Text)); CHECK(Text[0] == '\0');
    CHECK(Library_GetQueue(6, &q, &Start, Text, sizeof(Text)) == ESP_OK && strcmp(Text, "No album") == 0);

    CHECK(Open(kLibView_Songs) == kLibrary_Ready);
    ROWS("2 Become 1|10 Years|...Baby One More Time|Come Together|The Feels|Help!|Here Comes the Sun|loose|Real You|Scientist|Ｚebra|");
    Library_Artist(2, Text, sizeof(Text)); CHECK(strcmp(Text, "Britney") == 0);
    CHECK(Library_GetQueue(3, &q, &Start, Text, sizeof(Text)) == ESP_OK && Start == 3 && q.Count == 11 && strcmp(Text, "All songs") == 0);
    // By letter: signs and numbers, B, C, F, H, L, R, S, Z, and around.
    static const size_t Letters[] = {0, 2, 3, 4, 5, 7, 8, 9, 10};
    for (size_t k = 0; k < 9; ++k)
    {
        CHECK(Library_Jump(Letters[k], true) == Letters[(k + 1) % 9]);
        CHECK(Library_Jump(Letters[(k + 1) % 9], false) == Letters[k]);
    }
    CHECK(Library_Jump(6, false) == 5 && Library_Jump(1, false) == 0);

    CHECK(Open(kLibView_Genres) == kLibrary_Ready);
    ROWS("K-Pop:3|Pop:3|Rock:3|No genre:2|");
    CHECK(Open(kLibView_Years) == kLibrary_Ready);
    ROWS("2021:3|2007:2|1969:2|1965:1|No year:3|");
    CHECK(Library_Enter(1) == ESP_OK);
    ROWS("All Songs:2|Greatest Hits:1|Greatest Hits:1|");
    CHECK(TagReads == kSmallSongs);
}

// "é" can be one character, or "e" and an accent (names from a Mac).
static File_t Accents[] = {
    {"", "1.mp3", "Halo", "Beyonc\xC3\xA9", NULL, "One", "Pop", 2008, 1, 0, 10},
    {"", "2.mp3", "Irreplaceable", "Beyonce\xCC\x81", NULL, "One", "Pop", 2006, 2, 0, 10},
    {"", "3.mp3", "E\xCC\x81lan", "Zed", NULL, "One", "Pop", 2006, 3, 0, 10},
};
static void TestAccents(void)
{
    SetFiles(Accents, 3);
    CHECK(OpenAgain(kLibView_Artists) == kLibrary_Ready);
    ROWS("Beyonc\xC3\xA9:2|Zed:1|");
    CHECK(Open(kLibView_Songs) == kLibrary_Ready);
    ROWS("E\xCC\x81lan|Halo|Irreplaceable|");
    CHECK(Library_Jump(0, true) == 1 && Library_Jump(1, true) == 2 && Library_Jump(2, true) == 0);
    Library_Release();
}

// People by last name, bands as they are, and choosing it.
static File_t People[] = {
    {"", "1.mp3", "a", "Taylor Swift", NULL, NULL, NULL, 0, 0, 0, 77},
    {"", "2.mp3", "b", "Kate Bush", NULL, NULL, NULL, 0, 0, 0, 77},
    {"", "3.mp3", "c", "Pink Floyd", NULL, NULL, NULL, 0, 0, 0, 77},
    {"", "4.mp3", "d", "ABBA", NULL, NULL, NULL, 0, 0, 0, 77},
    {"", "5.mp3", "e", "Zyx Qwerty ", NULL, NULL, NULL, 0, 0, 0, 77},
    {"", "6.mp3", "f", "Bob Marley & The Wailers", NULL, NULL, NULL, 0, 0, 0, 77, "Marley, Bob & The Wailers"},
    {"", "7.mp3", "g", "Andy Gibb", NULL, NULL, NULL, 0, 0, 0, 77, "Gibb, Andy"},
    {"", "8.mp3", "h", "Andy Gibb", NULL, NULL, NULL, 0, 0, 0, 77},
    {"", "9.mp3", "i", "Green Day", NULL, NULL, NULL, 0, 0, 0, 77, "Green Day"},
};
static esp_err_t Swap(const char *pName, char *pSort, size_t Size) { return Library_SwapName(RowNamed(pName), pSort, Size); }
static void TestLastNames(void)
{
    char Sort[80], Path[100];
    snprintf(Path, sizeof(Path), "%s", CHOICES_PATH);
    (void)unlink(Path);
    SetFiles(People, 9);
    CHECK(OpenAgain(kLibView_Artists) == kLibrary_Ready);
    CheckIndex(9);
    ROWS("ABBA:1|Kate Bush:1|Andy Gibb:2|Green Day:1|Bob Marley & The Wailers:1|Pink Floyd:1|Taylor Swift:1|Zyx Qwerty :1|");
    CHECK(Library_Jump(0, true) == 1 && Library_Jump(1, true) == 2 && Library_Jump(2, true) == 4 && Library_Jump(4, false) == 2);
    // The right songs are behind each name.
    LibraryQueue_t q;
    size_t Start;
    CHECK(Library_GetQueue(2, &q, &Start, Sort, sizeof(Sort)) == ESP_OK && strcmp(QueueSongs(&q), "7.mp3|8.mp3|") == 0 && strcmp(Sort, "Andy Gibb") == 0);

    CHECK(Swap("ABBA", Sort, sizeof(Sort)) == ESP_ERR_NOT_SUPPORTED);
    CHECK(Swap("Zyx Qwerty ", Sort, sizeof(Sort)) == ESP_OK && strcmp(Sort, "Qwerty, Zyx") == 0);
    CHECK(Swap("Pink Floyd", Sort, sizeof(Sort)) == ESP_OK && strcmp(Sort, "Floyd, Pink") == 0);
    CHECK(Swap("Bob Marley & The Wailers", Sort, sizeof(Sort)) == ESP_OK && strcmp(Sort, "Bob Marley & The Wailers") == 0);
    CHECK(Swap("Taylor Swift", Sort, sizeof(Sort)) == ESP_OK && strcmp(Sort, "Taylor Swift") == 0);
    CHECK(Swap("Taylor Swift", Sort, sizeof(Sort)) == ESP_OK && strcmp(Sort, "Swift, Taylor") == 0);
    // Too little RAM just now: the lists still open, in the old order.
    TagReads = 0;
    FreeRam = 14000;
    CHECK(Open(kLibView_Artists) == kLibrary_Ready && Library_Count() == 8);
    CHECK(strncmp(Rows(), "ABBA:1|Kate Bush", 16) == 0);
    FreeRam = 100000;
    CHECK(Open(kLibView_Artists) == kLibrary_Ready && TagReads == 0);
    CheckIndex(9);
    ROWS("ABBA:1|Bob Marley & The Wailers:1|Kate Bush:1|Pink Floyd:1|Andy Gibb:2|Green Day:1|Zyx Qwerty :1|Taylor Swift:1|");
    // And back again, each with one line in the file.
    CHECK(Swap("Pink Floyd", Sort, sizeof(Sort)) == ESP_OK && strcmp(Sort, "Pink Floyd") == 0);
    CHECK(Swap("Bob Marley & The Wailers", Sort, sizeof(Sort)) == ESP_OK && strcmp(Sort, "Marley, Bob & The Wailers") == 0);
    FILE *f = fopen(Path, "rb");
    char Line[200];
    int Lines = 0;
    while (fgets(Line, sizeof(Line), f) != NULL) ++Lines;
    fclose(f);
    CHECK(Lines == 5);

    // The same file written on a computer.
    f = fopen(Path, "wb");
    fprintf(f, "\xEF\xBB\xBF# mine\r\nBand: kate bush\r\n\r\nPERSON: Green Day");
    fclose(f);
    CHECK(OpenAgain(kLibView_Artists) == kLibrary_Ready);
    ROWS("ABBA:1|Green Day:1|Andy Gibb:2|Kate Bush:1|Bob Marley & The Wailers:1|Pink Floyd:1|Taylor Swift:1|Zyx Qwerty :1|");
    CHECK(Swap("Zyx Qwerty ", Sort, sizeof(Sort)) == ESP_OK);
    CHECK(Open(kLibView_Artists) == kLibrary_Ready);
    ROWS("ABBA:1|Green Day:1|Andy Gibb:2|Kate Bush:1|Bob Marley & The Wailers:1|Pink Floyd:1|Zyx Qwerty :1|Taylor Swift:1|");
    // Power lost between taking the old file away and the new one's name.
    Library_Release();
    CHECK(rename(CHOICES_PATH, CHOICES_TEMP) == 0);
    CHECK(OpenAgain(kLibView_Artists) == kLibrary_Ready && strncmp(Rows(), "ABBA:1|Green Day:1|Andy Gibb", 28) == 0);
    Library_Release();
    CHECK(unlink(CHOICES_PATH) == 0);
}

static void TestUpdates(void)
{
    // A restart: nothing changed, nothing read.
    TagReads = 0;
    CurrentSlot = -1;
    CHECK(OpenAgain(kLibView_Years) == kLibrary_Ready && TagReads == 0);

    // A queue keeps working while songs change twice under it.
    LibraryQueue_t q;
    char Text[100];
    size_t Start;
    CHECK(Library_GetQueue(0, &q, &Start, Text, sizeof(Text)) == ESP_OK);
    char Before[2000];
    snprintf(Before, sizeof(Before), "%s", QueueSongs(&q));
    Library_SetQueueSlot(q.Slot);
    File_t Changed[14];
    memcpy(Changed, Small, sizeof(Small));
    const int n = sizeof(Small) / sizeof(Small[0]);
    Changed[5].Size = 11; Changed[5].Year = 1966; Changed[5].pTitle = "Yesterday";          // retagged
    CHECK((SetFiles(Changed, n), OpenAgain(kLibView_Years)) == kLibrary_Ready && TagReads == 1);
    ROWS("2021:3|2007:2|1969:2|1966:1|No year:3|");
    CheckIndex(kSmallSongs);
    CHECK(CurrentSlot != q.Slot && strcmp(QueueSongs(&q), Before) == 0);
    TagReads = 0;
    memmove(Changed + 4, Changed + 5, sizeof(File_t) * 8);                                   // one removed
    CHECK((SetFiles(Changed, n - 1), OpenAgain(kLibView_Years)) == kLibrary_Ready && TagReads == 0);
    ROWS("2021:3|2007:2|1969:1|1966:1|No year:3|");
    CheckIndex(kSmallSongs - 1);
    CHECK(CurrentSlot != q.Slot && strcmp(QueueSongs(&q), Before) == 0);
    Changed[n - 1] = (File_t){"New", "x.mp3", "New Song", "New One", NULL, "New", NULL, 2026, 1, 0, 9};
    CHECK((SetFiles(Changed, n), OpenAgain(kLibView_Years)) == kLibrary_Ready && TagReads == 1);
    ROWS("2026:1|2021:3|2007:2|1969:1|1966:1|No year:3|");
    CHECK(strcmp(QueueSongs(&q), Before) == 0);
    Library_SetQueueSlot(-1);

    // The card fills up at any moment: an error, and the next time it works.
    int Fails = 0;
    for (long Writes = 0;; ++Writes)
    {
        Changed[0].Size = 100 + (uint32_t)Writes;
        SetFiles(Changed, n);
        WritesLeft = Writes;
        const LibraryState_t s = OpenAgain(kLibView_Artists);
        WritesLeft = -1;
        if (s == kLibrary_Ready) break;
        CHECK(s == kLibrary_Failed && LastError == ESP_ERR_INVALID_SIZE && Library_Count() == 0);
        ++Fails;
    }
    CHECK(Fails > 20);
    CheckIndex(kSmallSongs);

    // Little RAM, no card, no songs.
    Changed[0].Size = 1;
    FreeRam = 14000;
    CHECK(OpenAgain(kLibView_Artists) == kLibrary_Failed && LastError == ESP_ERR_NO_MEM);
    FreeRam = 100000;
    CHECK(Open(kLibView_Artists) == kLibrary_Ready);
    CardIn = false;
    CHECK(OpenAgain(kLibView_Artists) == kLibrary_Failed && LastError == ESP_ERR_NOT_FOUND);
    CardIn = true;
    SetFiles(Changed, 0);
    CHECK(OpenAgain(kLibView_Artists) == kLibrary_Empty && Library_Count() == 0);
}

// Thousands of made-up songs, three to a file of tags.
static File_t *Many(int Count)
{
    static const char *const kWords[] = {"Love", "the", "Night", "Élan", "夜", "사랑", "Blue", "10", "2", "Ночь", "(Live)", "Of", "Zebra", "a", "Sun", "É"};
    File_t *f = calloc((size_t)Count, sizeof(File_t));
    uint32_t r = 12345;
#define RAND(n) (r = r * 1664525u + 1013904223u, (r >> 8) % (n))
    for (int k = 0; k < Count; ++k)
    {
        char b[300];
        const int Album = k / 11, Artist = Album / 3;
        if (k % 11 == 0) { snprintf(b, sizeof(b), "Artist %d/%s Album %d", Artist, kWords[Album % 16], Album); f[k].pFolder = strdup(b); }
        else f[k].pFolder = f[k - 1].pFolder;
        snprintf(b, sizeof(b), "%02d song.mp3", k % 11); f[k].pName = strdup(b);
        snprintf(b, sizeof(b), "%s %s %s", kWords[RAND(16)], kWords[RAND(16)], kWords[RAND(16)]); if (RAND(20)) f[k].pTitle = strdup(b);
        snprintf(b, sizeof(b), "%s %s %d", kWords[Artist % 16], kWords[Artist / 16 % 16], Artist); if (Artist % 50) f[k].pArtist = strdup(b);
        snprintf(b, sizeof(b), "%s %d", kWords[Album % 16], Album % 700); if (Album % 40) f[k].pAlbum = strdup(b);
        snprintf(b, sizeof(b), "%s", kWords[Artist % 12]); if (Artist % 13) f[k].pGenre = strdup(b);
        f[k].Year = Album % 30 ? (uint16_t)(1960 + Album % 67) : 0;
        f[k].Track = (uint16_t)(k % 11 + 1);
        f[k].Size = 1000 + (uint32_t)k;
    }
    return f;
}

static void RemoveIndexes(void)
{
    Library_Release();
    for (int k = 0; k < kSlots; ++k) { char Path[100]; SlotPath(k, Path, sizeof(Path)); (void)unlink(Path); }
}

static void TestMany(int Count, size_t Ram)
{
    RemoveIndexes();
    FreeRam = Ram;
    File_t *f = Many(Count);
    SetFiles(f, Count);
    TagReads = 0;
    CHECK(OpenAgain(kLibView_Songs) == kLibrary_Ready && TagReads == Count && Library_Count() == (size_t)Count);
    CheckIndex(Count);
    // Jumping through the letters gets all the way round, both ways.
    size_t Row = 0, Steps = 0;
    do { const size_t To = Library_Jump(Row, true); CHECK(To > Row || To == 0); Row = To; } while (Row != 0 && ++Steps < 200);
    CHECK(Steps > 5 && Steps < 60);
    size_t Back = 0;
    do { Row = Library_Jump(Row, false); } while (Row != 0 && ++Back < 200);
    CHECK(Back == Steps);
    // Add, change and remove a few in the middle: only those are read.
    f[Count / 2].Size = 5;
    f[Count / 3].Size = 6;
    memmove(f + Count / 4, f + Count / 4 + 4, sizeof(*f) * (size_t)(Count - Count / 4 - 4));
    SetFiles(f, Count - 4);
    TagReads = 0;
    CHECK(OpenAgain(kLibView_Artists) == kLibrary_Ready && TagReads == 2);
    CheckIndex(Count - 4);
    size_t Size;
    free(ReadAll(CurrentSlot, &Size));
    printf("%d songs with %u bytes free: index %u KB, ok\n", Count, (unsigned)Ram, (unsigned)(Size / 1024));
    Library_Release();
}

// The song quiz: titles that sound the same, and every song by its place.
static void TestQuiz(void)
{
    static const struct { const char *a, *b; bool Same; } kPairs[] = {
        {"Yesterday", "Yesterday (Remastered 2009)", true}, {"Yesterday", "yesterday - Live at Budokan", true},
        {"1979", "1979 - Remastered 2012", true}, {"Don't Stop", "Dont Stop!", true}, {"D\u00e9j\u00e0 Vu", "Deja vu [Demo]", true},
        {"01 - Help", "01 - Girl", false}, {"Part 1", "Part 2", false}, {"(Nothing But) Flowers", "(Nothing But) Flowers (Mix)", true},
        {"(Nothing But) Flowers", "(Nothing Else) Matters", false}, {"???", "!!!", false}, {"\u591c\u306b\u99c6\u3051\u308b", "\u602a\u7269", false},
        {"Alive", "Alive - Version 2", true}, {"Hello", "Hello Goodbye", false}, {"-", "- ", false}};
    for (size_t k = 0; k < sizeof(kPairs) / sizeof(kPairs[0]); ++k)
        if ((TitleId(kPairs[k].a) == TitleId(kPairs[k].b)) != kPairs[k].Same) { printf("titles: %s / %s\n", kPairs[k].a, kPairs[k].b); CHECK(false); }
    CHECK(TitleId("") == 0);
    // As the Songs list has them, whatever view is open.
    CHECK(OpenAgain(kLibView_Songs) == kLibrary_Ready);
    const size_t Count = Library_Count();
    CHECK(Count > 0 && Library_NumSongs() == Count);
    static char Rows[64][100];
    uint32_t n;
    for (size_t k = 0; k < Count && k < 64; ++k) CHECK(Library_Row(k, Rows[k], sizeof(Rows[k]), &n));
    CHECK(OpenAgain(kLibView_Artists) == kLibrary_Ready);
    static LibrarySong_t Song;
    for (size_t k = 0; k < Count && k < 64; ++k)
    {
        char Path[400];
        CHECK(Library_SongAt(k, &Song) && Song.Queue.Count == 1 && strncmp(Song.Title, Rows[k], 90) == 0);
        CHECK(Library_QueuePath(&Song.Queue, 0, Path, sizeof(Path)) && Path[0] != 0);
    }
    CHECK(!Library_SongAt(Count, &Song));
    Library_Release();
}

int main(void)
{
    RemoveIndexes();
    TestSmall();
    TestUpdates();
    TestAccents();
    TestLastNames();
    TestMany(300, 100000);
    TestQuiz();
    TestMany(300, 16000);
    TestMany(5000, 25000);
    TestMany(20000, 16000);
    TestMany(kMaxSongs, 100000);
    puts("PASS: library index: order, groups, updates, full card, little RAM, 65535 songs");
    return 0;
}

// Runs the update right away.
int xTaskCreate(void (*pTask)(void *), const char *pName, unsigned Stack, void *pArg, unsigned Priority, TaskHandle_t *p)
{
    (void)pName; (void)Stack; (void)Priority; (void)p;
    pTask(pArg);
    return pdPASS;
}
void vTaskDelete(TaskHandle_t t) { (void)t; }
int esp_console_cmd_register(const esp_console_cmd_t *p) { (void)p; return 0; }
int64_t esp_timer_get_time(void) { return 0; }
unsigned uxTaskGetStackHighWaterMark(TaskHandle_t t) { (void)t; return 0; }
