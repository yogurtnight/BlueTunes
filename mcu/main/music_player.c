#include "music_player.h"

#include "alarm_sound.h"
#include "audio_out.h"
#include "id3.h"
#include "library.h"
#include "loudness_scan.h"
#include "resampler.h"
#include "sd_card.h"
#include "sound_fx.h"

#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#include "minimp3.h"
#include "minimp3_scratch.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static const char *TAG = "Music";

enum {
    kMaxEntries = 256,
    kMinFreeForTitles = 24 * 1024,  // below this, lists show file names (titles cost RAM)
    kPathSize = 300,

    kInBufBytes = 3 * 1024,             // 2 max-size MP3 frames
    kRefillBelow = 1536,
    kSliceFrames = 32,                  // resampler input per call
    kOutFrames = 240,                   // >= 32 * 44100 / (8000 * 0.75) + 2 (slowest SPEED)
    kWriteTimeout_ms = 100,

    // minimp3's 16 KB scratch space is a separate heap block now (patched at
    // build time), so the task itself needs only a modest stack.
    kTaskStack = 5 * 1024 + 512,            // decoder scratch is on the heap, see minimp3_impl.c (sound check included: ~2.8 KB spare)
    kTaskPriority = 5,
    kTaskCore = 1,

    kRestartInsteadOfPrev_s = 3,

    // SHUFFLE ALL
    kMaxFolders = 256,
    kMaxAllSongs = 65535,

    // Stop (and free the player's ~50 KB of RAM) after sitting paused with no
    // headphones connected for this long. Bluetooth itself turns off sooner.
    kStopWhenNoOutput_ms = 5 * 60 * 1000,
    // A song picked while the headphones weren't connected waits this long
    // for them (Bluetooth is turned on and asked to connect meanwhile).
    kConnectWait_ms = 45 * 1000,

    // SOUND CHECK. A song with no measurement (and no loudness tag) gets a
    // quick one before it starts; the next song in the queue is measured
    // while this one plays, a frame of it per frame played.
    kQuickExcerpts = 4, kQuickSeconds = 1,
    kScanExcerpts = 6, kScanSeconds = 4,
    kScanStartAfter_s = 3,              // let the song get going first
    kQuickMinFree = 24 * 1024,          // quick measurement: ~2.5 KB (it borrows the song's decoder)
    kScanMinFree = 36 * 1024,           // background measurement of the next song: ~9.5 KB
    kScanMinBlock = 8 * 1024,
    kScanStopBelow = 25 * 1024,         // free RAM this low: stop measuring, Bluetooth comes first
    kScanKeep_s = 8,                    // a scan cut short still counts if it heard this much
    kLearnMin_s = 30,                   // a song played through is remembered if this long

    // Clips (the song quiz)
    kClipDrop = 3,                      // frames after a jump that aren't complete yet
    kClipListen = 9,                    // then listen until here (about 0.15 s): quiet?
    kClipQuiet = 600,                   // no sample above this (-35 dB)
    kClipTries = 8,
    kClipFrom = 80, kClipTo = 800,      // per mille of the song
};

#define LOUDNESS_CACHE MUSIC_ROOT "/.loudness.txt"

// Commands to the player task (bit flags)
enum {
    kCmd_Stop   = 1u << 0,
    kCmd_Load   = 1u << 1,
    kCmd_Next   = 1u << 2,
    kCmd_Prev   = 1u << 3,
    kCmd_Pause  = 1u << 4,
    kCmd_Resume = 1u << 5,
    kCmd_Seek   = 1u << 6,      // amount in SeekDelta
    kCmd_Skip   = kCmd_Stop | kCmd_Load | kCmd_Next | kCmd_Prev,
};

// One folder entry (24 bytes). Its strings live in the catalog's text chunks.
typedef struct {
    const char *pName;      // file or folder name
    const char *pTitle;     // songs: title from the tags (NULL: none)
    uint64_t AlbumKey;      // songs: album's first 8 bytes, case folded (sorting)
    uint32_t AlbumHash;     // songs: hash of the whole album name (0: no album)
    uint16_t Track;
    uint8_t Disc;
    bool Directory;
} Entry_t;

typedef enum {
    kEnd_Finished,
    kEnd_Next,
    kEnd_Prev,
    kEnd_Stop,
    kEnd_Load,
    kEnd_Error,
} TrackEnd_t;

// --- Catalog (menu/console side) ------------------------------------------
static char CatalogDir[kPathSize] = MUSIC_ROOT;
static Entry_t *Catalog;            // sized to the folder (grows while reading it)
static size_t CatalogCount;
static size_t CatalogSlots;

// Names and titles, packed into 2 KB chunks: no allocation per string, and
// nothing is ever copied to grow (so no moment needing twice the memory).
enum { kTextChunk = 2048 };
typedef struct TextChunk {
    struct TextChunk *pNext;
    size_t Used;
    size_t Size;
    char Data[];
} TextChunk_t;
static TextChunk_t *CatalogText;

#define ENTRY_NAME(e)  ((e)->pName)
#define ENTRY_TITLE(e) ((e)->pTitle)

// --- Play queue + status (shared, guarded by Lock) ------------------------
// The queue is a stretch of the library index (an artist, a genre...), a list
// of entries (each file is PlaylistDir + "/" + entry) or, for SHUFFLE ALL, the whole library: the folders under MUSIC and
// how many MP3s each holds; a song's file name is looked up when it starts,
// so a big library costs a few bytes per folder, not per song.
// Shuffled, the play order is a keyed permutation (no table).
typedef struct {
    char *pPath;
    uint32_t Songs;
} Folder_t;

static SemaphoreHandle_t Lock;
static char PlaylistDir[kPathSize];
static char **Playlist;         // list queue (NULL for the library queue)
static LibraryQueue_t FromIndex; // index queue (Count 0: not one)
static Folder_t *Folders;       // library queue
static size_t FolderCount;
static size_t PlaylistCount;    // songs in the queue
static size_t PlayPos;          // position in the play order
static bool ShuffleOn;          // the setting
static bool QueueShuffled;      // the queue's order now
static bool QueueOwnShuffle;    // it was started shuffled (SHUFFLE ALL, a folder): the setting doesn't apply
static uint32_t ShuffleKey;
static size_t ShuffleOffset;
static MusicStatus_t Status;
static volatile MusicRepeat_t Repeat;       // the setting
static uint32_t ClipId;             // what's queued is this clip (0: a normal queue)
static uint32_t LastClip;
static unsigned ClipAt;             // per mille
static TaskHandle_t PlayerTask;
static volatile bool WaitingToStart;    // picked before the headphones were connected
static const char *StopMessage = "";   // why playback stopped by itself (player task only)

static portMUX_TYPE CmdLock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t PendingCmd;
static int32_t SeekDelta;           // seconds asked for by MusicPlayer_Seek, not done yet

static MusicOutputReadyFn_t OutputReady;
static volatile bool AlarmOn;       // the timer's beeps
static volatile bool AlarmAlone;    // without a song
static AlarmTone_t AlarmTone;       // on headphones; the speaker's are made in audio_out
static int LastErrno;

static const char *const kNvsNamespace = "cm_audio";
static const char *const kNvsKeyShuffle = "shuffle";
static const char *const kNvsKeyRepeat = "repeat";

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
static void SendCommand(uint32_t Cmd)
{
    portENTER_CRITICAL(&CmdLock);
    PendingCmd |= Cmd;
    portEXIT_CRITICAL(&CmdLock);
    TaskHandle_t Task = PlayerTask;
    if (Task != NULL) xTaskNotifyGive(Task);
}

static uint32_t FetchCommands(void)
{
    portENTER_CRITICAL(&CmdLock);
    const uint32_t Cmd = PendingCmd;
    PendingCmd = 0;
    portEXIT_CRITICAL(&CmdLock);
    return Cmd;
}

static bool SkipPending(void)
{
    portENTER_CRITICAL(&CmdLock);
    const bool Pending = (PendingCmd & kCmd_Skip) != 0;
    portEXIT_CRITICAL(&CmdLock);
    return Pending;
}

static void UpdateStatus(MusicState_t State, const char *pMessage)
{
    xSemaphoreTake(Lock, portMAX_DELAY);
    Status.State = State;
    if (pMessage != NULL) snprintf(Status.Message, sizeof(Status.Message), "%s", pMessage);
    ++Status.Generation;
    xSemaphoreGive(Lock);
}

static bool HasMp3Extension(const char *pName)
{
    const char *pDot = strrchr(pName, '.');
    return pDot != NULL && strcasecmp(pDot, ".mp3") == 0;
}

enum { kKind_Skip, kKind_Song, kKind_Folder };

// What a folder entry is: an MP3, a folder, or something to skip (hidden
// files such as macOS's "._song.mp3", other file types).
static int EntryKind(const char *pDir, const struct dirent *pEntry)
{
    if (pEntry->d_name[0] == '.') return kKind_Skip;
    bool Directory = pEntry->d_type == DT_DIR;
    if (pEntry->d_type != DT_DIR && pEntry->d_type != DT_REG)
    {
        char Path[kPathSize];
        struct stat St;
        if (snprintf(Path, sizeof(Path), "%s/%s", pDir, pEntry->d_name) >= (int)sizeof(Path) ||
            stat(Path, &St) != 0) return kKind_Skip;
        Directory = S_ISDIR(St.st_mode);
    }
    if (Directory) return kKind_Folder;
    return HasMp3Extension(pEntry->d_name) ? kKind_Song : kKind_Skip;
}

// A song's file name without folders or extension (UTF-8, cut on a character).
static void TitleFromName(const char *pName, char *pOut, size_t OutSize)
{
    const char *pSlash = strrchr(pName, '/');
    if (pSlash != NULL) pName = pSlash + 1;
    char Temp[256];
    snprintf(Temp, sizeof(Temp), "%s", pName);
    char *pDot = strrchr(Temp, '.');
    if (pDot != NULL) *pDot = '\0';
    Id3_CopyUtf8(pOut, OutSize, Temp);
}

// ---------------------------------------------------------------------------
// Catalog
// ---------------------------------------------------------------------------
// Names in "natural" order: "2 Song" before "10 Song", case ignored.
static int CompareNames(const char *a, const char *b)
{
    while (*a != '\0' && *b != '\0')
    {
        if (*a >= '0' && *a <= '9' && *b >= '0' && *b <= '9')
        {
            while (*a == '0') ++a;
            while (*b == '0') ++b;
            size_t La = 0, Lb = 0;
            while (a[La] >= '0' && a[La] <= '9') ++La;
            while (b[Lb] >= '0' && b[Lb] <= '9') ++Lb;
            if (La != Lb) return La < Lb ? -1 : 1;
            const int c = strncmp(a, b, La);
            if (c != 0) return c;
            a += La;
            b += Lb;
            continue;
        }
        const int ca = tolower((unsigned char)*a), cb = tolower((unsigned char)*b);
        if (ca != cb) return ca < cb ? -1 : 1;
        ++a;
        ++b;
    }
    return *a == *b ? 0 : (*a == '\0' ? -1 : 1);
}

// Album sort key: the first 8 bytes, ASCII letters folded to lower case, so
// albums come out in (nearly) alphabetical order; the hash keeps albums that
// start alike apart. No copies of album names are kept.
static void AlbumKeys(const char *pAlbum, uint64_t *pKey, uint32_t *pHash)
{
    uint64_t Key = 0;
    uint32_t Hash = 2166136261u;            // FNV-1a
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)pAlbum; *p != '\0'; ++p, ++n)
    {
        const unsigned char c = (unsigned char)tolower(*p);
        if (n < 8) Key |= (uint64_t)c << (56 - 8 * n);
        Hash = (Hash ^ c) * 16777619u;
    }
    *pKey = Key;
    *pHash = n > 0 ? (Hash != 0 ? Hash : 1) : 0;
}

// An album folder's name from its songs' tags: the album of its first songs
// (up to 3), if they agree. Lets "Formula of Love: O+T=<3" show as itself,
// though Windows can't put ':' or '<' in a folder name. false: none.
static bool FolderAlbum(const char *pDir, Id3Tags_t *pTags, char *pOut, size_t OutSize)
{
    DIR *pD = opendir(pDir);
    if (pD == NULL) return false;
    size_t Songs = 0;
    bool Agree = true;
    pOut[0] = '\0';
    struct dirent *pEntry;
    while (Agree && Songs < 3 && (pEntry = readdir(pD)) != NULL)
    {
        if (EntryKind(pDir, pEntry) != kKind_Song) continue;
        char Path[kPathSize];
        if (snprintf(Path, sizeof(Path), "%s/%s", pDir, pEntry->d_name) >= (int)sizeof(Path)) continue;
        ++Songs;
        if (!Id3_ReadPath(Path, pTags, false) || pTags->Album[0] == '\0') { Agree = false; break; }
        if (pOut[0] == '\0') snprintf(pOut, OutSize, "%s", pTags->Album);
        else if (strcmp(pOut, pTags->Album) != 0) Agree = false;
    }
    closedir(pD);
    return Agree && Songs > 0 && pOut[0] != '\0';
}

// Console: a tag field as text and as bytes (to see exactly what is stored).
static void PrintField(const char *pLabel, const char *pText)
{
    printf("%s: \"%s\"\n%*s  bytes:", pLabel, pText, (int)strlen(pLabel), "");
    for (const unsigned char *p = (const unsigned char *)pText; *p != '\0'; ++p) printf(" %02X", *p);
    printf("\n");
}

// Folders first, by name. Then songs as their albums run: album, disc, track
// (songs without tags after the rest, by file name).
static int CompareEntries(const void *pA, const void *pB)
{
    const Entry_t *A = pA, *B = pB;
    if (A->Directory != B->Directory) return A->Directory ? -1 : 1;
    if (!A->Directory)
    {
        const bool TaggedA = A->AlbumHash != 0 || A->Track != 0;
        const bool TaggedB = B->AlbumHash != 0 || B->Track != 0;
        if (TaggedA != TaggedB) return TaggedA ? -1 : 1;
        if (TaggedA)
        {
            if (A->AlbumKey != B->AlbumKey) return A->AlbumKey < B->AlbumKey ? -1 : 1;
            if (A->AlbumHash != B->AlbumHash) return A->AlbumHash < B->AlbumHash ? -1 : 1;
            // Songs with a track number first (no disc number means disc 1),
            // then the album's songs without one.
            if ((A->Track == 0) != (B->Track == 0)) return A->Track == 0 ? 1 : -1;
            const unsigned DiscA = A->Disc != 0 ? A->Disc : 1, DiscB = B->Disc != 0 ? B->Disc : 1;
            if (DiscA != DiscB) return DiscA < DiscB ? -1 : 1;
            if (A->Track != B->Track) return A->Track < B->Track ? -1 : 1;
        }
    }
    return CompareNames(ENTRY_NAME(A), ENTRY_NAME(B));
}

void MusicPlayer_CloseCatalog(void)
{
    free(Catalog);
    Catalog = NULL;
    CatalogCount = CatalogSlots = 0;
    while (CatalogText != NULL)
    {
        TextChunk_t *pNext = CatalogText->pNext;
        free(CatalogText);
        CatalogText = pNext;
    }
}

// Stores a string in the text chunks. NULL: out of memory.
static const char *AddText(const char *pText)
{
    const size_t Length = strlen(pText) + 1;
    if (CatalogText == NULL || CatalogText->Used + Length > CatalogText->Size)
    {
        const size_t Size = Length > kTextChunk ? Length : kTextChunk;
        TextChunk_t *pChunk = malloc(sizeof(TextChunk_t) + Size);
        if (pChunk == NULL) return NULL;
        pChunk->pNext = CatalogText;
        pChunk->Used = 0;
        pChunk->Size = Size;
        CatalogText = pChunk;
    }
    char *p = CatalogText->Data + CatalogText->Used;
    memcpy(p, pText, Length);
    CatalogText->Used += Length;
    return p;
}

// Room for one more entry. false: out of memory.
static bool AddSlot(void)
{
    if (CatalogCount < CatalogSlots) return true;
    const size_t Slots = CatalogSlots == 0 ? 32 : (CatalogSlots * 2 > kMaxEntries ? kMaxEntries : CatalogSlots * 2);
    Entry_t *p = realloc(Catalog, Slots * sizeof(Entry_t));
    if (p == NULL) return false;
    Catalog = p;
    CatalogSlots = Slots;
    return true;
}

static esp_err_t ReadCatalog(size_t *pCount)
{
    MusicPlayer_CloseCatalog();
    *pCount = 0;

    sdmmc_card_t *pCard = NULL;
    esp_err_t Result = SDCard_Mount(&pCard);
    if (Result != ESP_OK) return Result;

    DIR *pDir = opendir(CatalogDir);
    if (pDir == NULL && strcmp(CatalogDir, MUSIC_ROOT) == 0)
    {
        // No MUSIC folder yet: create it (handy for copying songs over USB)
        // and treat it as an empty library. Don't rely on the exact errno
        // FATFS reports for a missing folder.
        LastErrno = errno;
        struct stat St;
        if (stat(MUSIC_ROOT, &St) != 0)
        {
            (void)mkdir(MUSIC_ROOT, 0777);
            Result = ESP_OK;
            goto Done;
        }
        pDir = opendir(CatalogDir);
    }
    if (pDir == NULL)
    {
        LastErrno = errno;
        Result = ESP_FAIL;
        goto Done;
    }

    struct dirent *pEntry;
    while ((pEntry = readdir(pDir)) != NULL && CatalogCount < kMaxEntries)
    {
        // Skip ".", "..", and hidden files such as the "._song.mp3" files
        // that macOS leaves on SD cards.
        if (pEntry->d_name[0] == '.') continue;

        bool Directory = pEntry->d_type == DT_DIR;
        if (pEntry->d_type != DT_DIR && pEntry->d_type != DT_REG)
        {
            char Path[kPathSize];
            struct stat St;
            if (snprintf(Path, sizeof(Path), "%s/%s", CatalogDir, pEntry->d_name) >= (int)sizeof(Path) ||
                stat(Path, &St) != 0) continue;
            Directory = S_ISDIR(St.st_mode);
        }
        if (!Directory && !HasMp3Extension(pEntry->d_name)) continue;
        if (strlen(CatalogDir) + 1 + strlen(pEntry->d_name) + 1 > kPathSize) continue;

        const char *pName = AddSlot() ? AddText(pEntry->d_name) : NULL;
        if (pName == NULL)
        {
            Result = ESP_ERR_NO_MEM;
            break;
        }
        Catalog[CatalogCount] = (Entry_t){.pName = pName, .pTitle = NULL, .Directory = Directory};
        ++CatalogCount;
    }
    closedir(pDir);

    // Tags: titles for the list, album and track numbers for the order.
    if (Result == ESP_OK)
    {
        const int64_t Start_us = esp_timer_get_time();
        size_t Tagged = 0;
        bool TitlesSkipped = false;
        Id3Tags_t *pTags = malloc(sizeof(Id3Tags_t));
        for (size_t k = 0; pTags != NULL && k < CatalogCount; ++k)
        {
            Entry_t *e = &Catalog[k];
            char Path[kPathSize];
            if (snprintf(Path, sizeof(Path), "%s/%s", CatalogDir, ENTRY_NAME(e)) >= (int)sizeof(Path)) continue;
            if (e->Directory)
            {
                char Album[sizeof(pTags->Album)];
                if (heap_caps_get_free_size(MALLOC_CAP_8BIT) >= kMinFreeForTitles &&
                    FolderAlbum(Path, pTags, Album, sizeof(Album)))
                {
                    e->pTitle = AddText(Album);
                }
                continue;
            }
            if (!Id3_ReadPath(Path, pTags, true)) continue;
            ++Tagged;
            if (pTags->Title[0] != '\0')
            {
                // Keep a reserve for Bluetooth and game sound (sorting needs no RAM).
                if (heap_caps_get_free_size(MALLOC_CAP_8BIT) < kMinFreeForTitles) TitlesSkipped = true;
                else e->pTitle = AddText(pTags->Title);
            }
            AlbumKeys(pTags->Album, &e->AlbumKey, &e->AlbumHash);
            e->Track = pTags->Track;
            e->Disc = pTags->Disc > 255 ? 255 : (uint8_t)pTags->Disc;
        }
        free(pTags);
        printf("MUSIC tags: %u of %u entries tagged, %lu ms%s\n", (unsigned)Tagged, (unsigned)CatalogCount,
               (unsigned long)((esp_timer_get_time() - Start_us) / 1000),
               TitlesSkipped ? " (low RAM: some titles left out, file names shown)" : "");
    }
    if (Result == ESP_OK && CatalogCount > 1) qsort(Catalog, CatalogCount, sizeof(Entry_t), CompareEntries);
    // Give back what the list grew past (the last text chunk can't move: the
    // entries point into it, so it keeps its spare room).
    if (Catalog != NULL && CatalogCount > 0 && CatalogCount < CatalogSlots)
    {
        Entry_t *p = realloc(Catalog, CatalogCount * sizeof(Entry_t));
        if (p != NULL) { Catalog = p; CatalogSlots = CatalogCount; }
    }

Done:
    {
        const esp_err_t Unmount = SDCard_Unmount(pCard);
        if (Result == ESP_OK) Result = Unmount;
    }
    if (Result != ESP_OK)
    {
        MusicPlayer_CloseCatalog();
        return Result;
    }
    *pCount = CatalogCount;
    return ESP_OK;
}

esp_err_t MusicPlayer_OpenCatalog(size_t *pCount)
{
    if (pCount == NULL) return ESP_ERR_INVALID_ARG;
    esp_err_t Result = ReadCatalog(pCount);
    if (Result != ESP_OK && !MusicPlayer_AtRoot())
    {
        // The folder we were in may have been removed; start over at the top.
        snprintf(CatalogDir, sizeof(CatalogDir), "%s", MUSIC_ROOT);
        Result = ReadCatalog(pCount);
    }
    return Result;
}

const char *MusicPlayer_NameAt(size_t Index)
{
    return Index < CatalogCount ? ENTRY_NAME(&Catalog[Index]) : NULL;
}

const char *MusicPlayer_TitleAt(size_t Index)
{
    return Index < CatalogCount ? ENTRY_TITLE(&Catalog[Index]) : NULL;
}

bool MusicPlayer_IsDirectory(size_t Index)
{
    return Index < CatalogCount && Catalog[Index].Directory;
}

int MusicPlayer_LastErrno(void)
{
    return LastErrno;
}

bool MusicPlayer_AtRoot(void)
{
    return strcmp(CatalogDir, MUSIC_ROOT) == 0;
}

esp_err_t MusicPlayer_Enter(size_t Index, size_t *pCount)
{
    if (!MusicPlayer_IsDirectory(Index) || pCount == NULL) return ESP_ERR_INVALID_ARG;
    const size_t Length = strlen(CatalogDir);
    if (Length + 1 + strlen(ENTRY_NAME(&Catalog[Index])) + 1 > sizeof(CatalogDir)) return ESP_ERR_INVALID_SIZE;
    CatalogDir[Length] = '/';
    strcpy(CatalogDir + Length + 1, ENTRY_NAME(&Catalog[Index]));
    return ReadCatalog(pCount);
}

esp_err_t MusicPlayer_Parent(size_t *pCount, size_t *pSelected)
{
    if (pCount == NULL || pSelected == NULL) return ESP_ERR_INVALID_ARG;
    *pSelected = 0;
    if (MusicPlayer_AtRoot()) return ReadCatalog(pCount);

    char *pSlash = strrchr(CatalogDir, '/');
    char Child[kPathSize];
    snprintf(Child, sizeof(Child), "%s", pSlash + 1);
    *pSlash = '\0';
    const esp_err_t Result = ReadCatalog(pCount);
    for (size_t k = 0; Result == ESP_OK && k < CatalogCount; ++k)
    {
        if (Catalog[k].Directory && strcmp(ENTRY_NAME(&Catalog[k]), Child) == 0)
        {
            *pSelected = k;
            break;
        }
    }
    return Result;
}

// ---------------------------------------------------------------------------
// Playback task
// ---------------------------------------------------------------------------
static bool CommandPending(void)
{
    portENTER_CRITICAL(&CmdLock);
    const bool Pending = PendingCmd != 0;
    portEXIT_CRITICAL(&CmdLock);
    return Pending;
}

static void PutAlarm(int16_t *pSamples, size_t Frames)
{
    const bool On = AlarmOn, Speaker = AudioOut_IsOnSpeaker();
    AlarmSound_Duck(pSamples, Frames, On, Speaker);
    if (On && !Speaker) AlarmSound_Add(&AlarmTone, pSamples, Frames, AudioOut_GetRate(), kAlarm_HeadphonePeak, false);
}

// The timer's beeps by themselves, until they end or a command comes.
static void PlayAlarm(void)
{
    enum { kFrames = 64 };
    int16_t Out[kFrames * 2];
    AlarmTone = (AlarmTone_t){0};
    AudioOut_SetActive(true);
    while (AlarmOn && !CommandPending())
    {
        if (OutputReady != NULL && !OutputReady())
        {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        memset(Out, 0, sizeof(Out));
        PutAlarm(Out, kFrames);
        size_t Sent = 0;
        while (Sent < sizeof(Out) && AlarmOn && !CommandPending())
        {
            const size_t Now = AudioOut_Write((const int16_t *)((const uint8_t *)Out + Sent), sizeof(Out) - Sent, kWriteTimeout_ms);
            if (Now == 0 && !AudioOut_IsReady()) { vTaskDelay(pdMS_TO_TICKS(100)); break; }
            if (Now == 0 && OutputReady != NULL && !OutputReady()) break;
            Sent += Now;
        }
    }
    AudioOut_SetActive(false);
    AudioOut_Flush();
}

// Waits while paused. Returns any skip commands that arrived; 0 means resume.
static uint32_t WaitWhilePaused(const char *pReason)
{
    AudioOut_SetActive(false);
    UpdateStatus(kMusic_Paused, pReason);
    TickType_t NoOutputSince = xTaskGetTickCount();
    for (;;)
    {
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
        if (AlarmOn) PlayAlarm();
        const uint32_t Cmd = FetchCommands();
        if (Cmd & kCmd_Skip) return Cmd & kCmd_Skip;
        if (Cmd & kCmd_Seek) return kCmd_Seek;      // seek, then pause again (still paused here)
        if (OutputReady == NULL || OutputReady())
        {
            NoOutputSince = xTaskGetTickCount();
        }
        else if (xTaskGetTickCount() - NoOutputSince > pdMS_TO_TICKS(kStopWhenNoOutput_ms))
        {
            return kCmd_Stop;
        }
        if (Cmd & kCmd_Resume)
        {
            if (OutputReady == NULL || OutputReady()) break;
            UpdateStatus(kMusic_Paused, "Connect headphones");
        }
    }
    AudioOut_SetActive(true);
    UpdateStatus(kMusic_Playing, "");
    return 0;
}

// A song was picked while the headphones weren't connected (the backend is
// connecting them): start by itself as soon as they're ready.
static uint32_t WaitForHeadphones(void)
{
    AudioOut_SetActive(false);
    UpdateStatus(kMusic_Paused, "Connecting headphones");
    const TickType_t Since = xTaskGetTickCount();
    for (;;)
    {
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(250));
        const uint32_t Cmd = FetchCommands();
        if (Cmd & kCmd_Skip) return Cmd & kCmd_Skip;
        if (Cmd & kCmd_Pause)
        {
            WaitingToStart = false;
            return WaitWhilePaused("");
        }
        if (OutputReady == NULL || OutputReady()) break;
        if (xTaskGetTickCount() - Since > pdMS_TO_TICKS(kConnectWait_ms))
        {
            WaitingToStart = false;
            StopMessage = "Headphones didn't connect";
            return kCmd_Stop;
        }
    }
    WaitingToStart = false;
    AudioOut_SetActive(true);
    UpdateStatus(kMusic_Playing, "");
    return 0;
}

static TrackEnd_t CommandToEnd(uint32_t Cmd)
{
    if (Cmd & kCmd_Stop) return kEnd_Stop;
    if (Cmd & kCmd_Load) return kEnd_Load;
    if (Cmd & kCmd_Prev) return kEnd_Prev;
    return kEnd_Next;
}

// Allocated as separate blocks: with Bluetooth on, free RAM is fragmented
// into pieces too small for one big allocation.
typedef struct {
    Mp3Decoder_t *pDec;
    uint8_t *In;
    int16_t *Pcm;
    int16_t *Out;
} Buffers_t;

static void FreeBuffers(Buffers_t *pB)
{
    if (pB == NULL) return;
    Mp3Decoder_Destroy(pB->pDec);
    free(pB->Out);
    free(pB->Pcm);
    free(pB->In);
    free(pB);
}

static MusicMemoryHook_t MemoryHook;

void MusicPlayer_SetMemoryHook(MusicMemoryHook_t Hook)
{
    MemoryHook = Hook;
}

static Buffers_t *AllocBuffers(void)
{
    Buffers_t *pB = calloc(1, sizeof(Buffers_t));
    if (pB == NULL) return NULL;
    // Biggest first, while the most room is left.
    pB->pDec = Mp3Decoder_Create();
    pB->Pcm = heap_caps_malloc(MINIMP3_MAX_SAMPLES_PER_FRAME * sizeof(int16_t), MALLOC_CAP_8BIT);
    pB->In = heap_caps_malloc(kInBufBytes, MALLOC_CAP_8BIT);
    pB->Out = heap_caps_malloc(kOutFrames * 2 * sizeof(int16_t), MALLOC_CAP_8BIT);
    if (pB->pDec == NULL || pB->Pcm == NULL || pB->In == NULL || pB->Out == NULL)
    {
        printf("MUSIC alloc failed: decoder=%p pcm=%p in=%p out=%p\n",
               (void *)pB->pDec, (void *)pB->Pcm, (void *)pB->In, (void *)pB->Out);
        FreeBuffers(pB);
        return NULL;
    }
    uint32_t Dram, Iram;
    Mp3Decoder_Usage(pB->pDec, &Dram, &Iram);
    if (AudioOut_IsVerbose())
        printf("MUSIC decoder: %lu bytes in RAM, %lu in IRAM\n", (unsigned long)Dram, (unsigned long)Iram);
    return pB;
}

static bool PausePending(void)
{
    portENTER_CRITICAL(&CmdLock);
    const bool Pending = (PendingCmd & kCmd_Pause) != 0;
    portEXIT_CRITICAL(&CmdLock);
    return Pending;
}

// Pushes resampled audio out. Gives up early (returning false) if a command
// arrives or the output goes away: if the headphones disconnect nothing drains
// the buffer, so waiting for space would otherwise block forever.
static bool WriteOut(int16_t *pSamples, size_t Frames)
{
    if (AlarmOn || AlarmSound_IsBusy()) PutAlarm(pSamples, Frames);
    const uint8_t *pBytes = (const uint8_t *)pSamples;
    size_t Left = Frames * 4;
    while (Left > 0)
    {
        if (SkipPending() || PausePending()) return false;
        if (OutputReady != NULL && !OutputReady()) return false;
        const size_t Sent = AudioOut_Write((const int16_t *)pBytes, Left, kWriteTimeout_ms);
        if (Sent == 0 && !AudioOut_IsReady()) return false;    // no buffer: don't spin
        pBytes += Sent;
        Left -= Sent;
    }
    return true;
}

// Speed check for the log: share of real time spent reading, decoding and
// waiting for room in the output buffer, per ~3 s of decoded audio.
typedef struct {
    int64_t ReadUs, DecodeUs, WaitUs, SlowestReadUs;
    uint64_t Frames;
} Speed_t;

static void ReportSpeed(Speed_t *pS, uint32_t Rate)
{
    if (Rate == 0 || pS->Frames < 3u * Rate) return;
    if (!AudioOut_IsVerbose())
    {
        memset(pS, 0, sizeof(*pS));
        return;
    }
    const int64_t AudioUs = (int64_t)(pS->Frames * 1000000u / Rate);
    printf("MUSIC speed: read=%d%% decode=%d%% waiting=%d%% (slowest read %d ms)\n",
           (int)(pS->ReadUs * 100 / AudioUs), (int)(pS->DecodeUs * 100 / AudioUs),
           (int)(pS->WaitUs * 100 / AudioUs), (int)(pS->SlowestReadUs / 1000));
    memset(pS, 0, sizeof(*pS));
}

// Length of an MP3 from its first frame: the frame count in a Xing/Info or
// VBRI header (VBR files), else the size at the first frame's bitrate (CBR).
// Reads from the current position into pBuf and goes back there. *pKbps: the
// first frame's bitrate (0: no frame found).
static uint32_t Mp3Duration(FILE *pFile, long AudioBytes, uint8_t *pBuf, size_t BufSize, uint32_t *pKbps)
{
    static const uint16_t kKbps1[16] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
    static const uint16_t kKbps2[16] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0};
    static const uint32_t kRates[3][3] = {{44100, 48000, 32000}, {22050, 24000, 16000}, {11025, 12000, 8000}};
    *pKbps = 0;
    const long Start = ftell(pFile);
    const size_t Got = fread(pBuf, 1, BufSize, pFile);
    (void)fseek(pFile, Start, SEEK_SET);
    for (size_t k = 0; k + 4 <= Got; ++k)
    {
        const uint8_t *h = pBuf + k;
        if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0) continue;
        const unsigned Version = (h[1] >> 3) & 3;      // 3: MPEG-1, 2: MPEG-2, 0: MPEG-2.5
        const unsigned Layer = (h[1] >> 1) & 3;        // 1: Layer III
        const unsigned BitrateIndex = h[2] >> 4, RateIndex = (h[2] >> 2) & 3;
        if (Version == 1 || Layer != 1 || BitrateIndex == 0 || BitrateIndex == 15 || RateIndex == 3) continue;
        const bool Mpeg1 = Version == 3;
        const bool Mono = (h[3] >> 6) == 3;
        const uint32_t Rate = kRates[Mpeg1 ? 0 : Version == 2 ? 1 : 2][RateIndex];
        const uint32_t SamplesPerFrame = Mpeg1 ? 1152 : 576;
        *pKbps = Mpeg1 ? kKbps1[BitrateIndex] : kKbps2[BitrateIndex];
        const size_t Side = Mpeg1 ? (Mono ? 17 : 32) : (Mono ? 9 : 17);
        uint32_t Frames = 0;
        const uint8_t *x = h + 4 + Side;
        if (k + 4 + Side + 12 <= Got && (memcmp(x, "Xing", 4) == 0 || memcmp(x, "Info", 4) == 0) && (x[7] & 1))
            Frames = ((uint32_t)x[8] << 24) | ((uint32_t)x[9] << 16) | ((uint32_t)x[10] << 8) | x[11];
        const uint8_t *v = h + 4 + 32;
        if (Frames == 0 && k + 4 + 32 + 18 <= Got && memcmp(v, "VBRI", 4) == 0)
            Frames = ((uint32_t)v[14] << 24) | ((uint32_t)v[15] << 16) | ((uint32_t)v[16] << 8) | v[17];
        if (Frames != 0) return (uint32_t)((uint64_t)Frames * SamplesPerFrame / Rate);
        return *pKbps != 0 ? (uint32_t)((uint64_t)AudioBytes * 8 / (*pKbps * 1000u)) : 0;
    }
    return 0;
}

// "+6.1"-style text for centi-dB (no float printf needed).
static const char *DbText(int32_t CentiDb, char *pBuf, size_t Size)
{
    const long a = labs((long)CentiDb);
    snprintf(pBuf, Size, "%c%ld.%ld", CentiDb < 0 ? '-' : '+', a / 100, (a % 100) / 10);
    return pBuf;
}

static const char *BelowCard(const char *pPath)
{
    return strncmp(pPath, "/sdcard/", 8) == 0 ? pPath + 8 : pPath;
}

static void FinishScan(LoudScan_t **ppScan, uint32_t MinSeconds)
{
    if (*ppScan == NULL) return;
    uint32_t Seconds = 0;
    const int32_t Db = LoudScan_Result(*ppScan, &Seconds);
    const uint32_t Key = LoudScan_Key(*ppScan);
    LoudScan_Close(*ppScan);
    *ppScan = NULL;
    if (Db != INT32_MIN && Seconds >= MinSeconds)
    {
        (void)LoudCache_Store(LOUDNESS_CACHE, Key, Db, false);
        char t[16];
        printf("MUSIC sound check: next song measured, %s dB from %lu s\n", DbText(Db, t, sizeof(t)),
               (unsigned long)Seconds);
    }
}

// Clip: the number of the clip this is (0: the whole song), At per mille in.
static TrackEnd_t PlayFile(Buffers_t *pB, const char *pPath, const char *pNextPath, uint32_t Clip, unsigned At)
{
    Speed_t Speed = {0};
    FILE *pFile = fopen(pPath, "rb");
    if (pFile == NULL)
    {
        printf("MUSIC cannot open file, errno=%d\n", errno);
        return kEnd_Error;
    }
    // Tags: what the screen shows. Leaves the file at the audio (embedded
    // album art must not be mistaken for it).
    int32_t TagGain = INT32_MIN;
    {
        // (A song without tags clears the last song's artist and album.)
        static Id3Tags_t Tags;      // player task only
        (void)Id3_Read(pFile, &Tags, true);
        if (Tags.HasGain)
            TagGain = Tags.GainCentiDb + (Tags.GainIsReplayGain ? kSoundFx_ReplayGainOffsetCentiDb
                                                                : kSoundFx_ItunesOffsetCentiDb);
        if (Clip != 0) Tags.Title[0] = Tags.Artist[0] = Tags.Album[0] = '\0';      // (not telling)
        xSemaphoreTake(Lock, portMAX_DELAY);
        if (Tags.Title[0] != '\0') Id3_CopyUtf8(Status.Title, sizeof(Status.Title), Tags.Title);
        Id3_CopyUtf8(Status.Artist, sizeof(Status.Artist), Tags.Artist);
        Id3_CopyUtf8(Status.Album, sizeof(Status.Album), Tags.Album);
        ++Status.Generation;
        xSemaphoreGive(Lock);
    }
    // Where the audio is (for skimming): after the tags, up to an ID3v1 tag.
    const long AudioStart = ftell(pFile);
    long AudioEnd = AudioStart;
    if (fseek(pFile, 0, SEEK_END) == 0) AudioEnd = ftell(pFile);
    const long FileSize = AudioEnd;
    if (AudioEnd - AudioStart >= 128 && fseek(pFile, AudioEnd - 128, SEEK_SET) == 0)
    {
        char Tag[3];
        if (fread(Tag, 1, 3, pFile) == 3 && memcmp(Tag, "TAG", 3) == 0) AudioEnd -= 128;
    }
    (void)fseek(pFile, AudioStart, SEEK_SET);
    uint32_t FirstKbps = 0;
    const uint32_t HeaderDuration = Mp3Duration(pFile, AudioEnd - AudioStart, pB->In, kInBufBytes, &FirstKbps);
    xSemaphoreTake(Lock, portMAX_DELAY);
    Status.Duration_s = HeaderDuration;
    ++Status.Generation;
    xSemaphoreGive(Lock);
    uint64_t ConsumedBytes = 0;     // audio frames decoded, for the average bitrate
    portENTER_CRITICAL(&CmdLock);   // skimming left over from the last song isn't for this one
    SeekDelta = 0;
    PendingCmd &= ~kCmd_Seek;
    portEXIT_CRITICAL(&CmdLock);

    // SOUND CHECK: this song's gain (measured before, else its loudness tag,
    // else a quick measurement now), and whether the next song needs measuring.
    int32_t SongGain = 0;
    bool Learn = false;             // measure this whole song as it plays
    bool ScanNext = false;
    static SoundLoudness_t Meter;   // player task only
    memset(&Meter, 0, sizeof(Meter));
    LoudScan_t *pScan = NULL;
    unsigned ScanEvery = 1, ScanTick = 0;
    uint32_t ScanUnderruns = 0;
    const uint32_t Key = SoundFx_SongKey(BelowCard(pPath), (uint32_t)FileSize);
    if (SoundFx_GetSoundCheck())
    {
        LoudCacheEntry_t E[2] = {{.Key = Key}, {.Key = 0}};
        unsigned N = 1;
        struct stat St;
        if (pNextPath != NULL && pNextPath[0] != '\0' && strcmp(pNextPath, pPath) != 0 && stat(pNextPath, &St) == 0)
        {
            E[1].Key = SoundFx_SongKey(BelowCard(pNextPath), (uint32_t)St.st_size);
            N = 2;
        }
        LoudCache_Lookup(LOUDNESS_CACHE, E, N);
        ScanNext = N == 2 && E[1].CentiDb == INT32_MIN;
        Learn = !E[0].Whole;
        const char *pFrom = "measured before";
        if (E[0].CentiDb != INT32_MIN) SongGain = SoundFx_GainFor(E[0].CentiDb);
        else if (TagGain != INT32_MIN)
        {
            SongGain = TagGain > kSoundFx_MaxGainCentiDb ? kSoundFx_MaxGainCentiDb
                     : TagGain < -kSoundFx_MaxGainCentiDb ? -kSoundFx_MaxGainCentiDb : TagGain;
            pFrom = "from its tags";
        }
        else
        {
            // With the song's own decoder (idle until the song starts): the
            // music is just starting, and so is the Bluetooth stream, which
            // needs memory right now too.
            pFrom = "not measured (low memory)";
            LoudScan_t *pQuick = heap_caps_get_free_size(MALLOC_CAP_8BIT) >= kQuickMinFree
                ? LoudScan_Open(pPath, pB->pDec, true, pB->Pcm, kQuickExcerpts, kQuickSeconds) : NULL;
            if (pQuick != NULL)
            {
                unsigned Steps = 0;
                while (LoudScan_Step(pQuick))
                    if ((++Steps & 7) == 0 && SkipPending()) break;
                uint32_t Seconds = 0;
                const int32_t Db = LoudScan_Result(pQuick, &Seconds);
                LoudScan_Close(pQuick);
                pFrom = "not measured";
                if (Db != INT32_MIN && Seconds >= 2)
                {
                    SongGain = SoundFx_GainFor(Db);
                    (void)LoudCache_Store(LOUDNESS_CACHE, Key, Db, false);
                    pFrom = "quick measurement";
                }
            }
        }
        char t[16];
        printf("MUSIC sound check: %s dB (%s)%s, free=%u\n", DbText(SongGain, t, sizeof(t)), pFrom,
               ScanNext ? ", will measure the next song" : "", (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT));
    }

    Mp3Decoder_Reset(pB->pDec);

    const long AudioBytes = AudioEnd - AudioStart;
    bool ClipHeard = Clip == 0;
    int ClipFrames = 0, ClipPeak = 0, ClipTries = 0;
    if (Clip != 0)
    {
        Learn = false;
        (void)fseek(pFile, AudioStart + (long)((int64_t)AudioBytes * At / 1000), SEEK_SET);
    }

    Resampler_t Resampler = {0};
    uint16_t CurSpeed = SoundFx_GetSpeed();
    bool Seeked = false;
    // Whole-song figures for the log (CPU shares, dropouts).
    int64_t SongReadUs = 0, SongDecodeUs = 0, SongFxUs = 0, SongScanUs = 0;
    const uint32_t SongStartUnderruns = AudioOut_GetUnderruns();
    uint32_t Rate = 0;
    uint32_t OutRate = 0;       // the output's rate (44.1 kHz Bluetooth, 43.69 kHz FPGA)
    uint64_t DecodedFrames = 0;
    uint32_t ShownSeconds = 0;
    size_t Avail = 0, Pos = 0;
    bool Eof = false, ForceRefill = false, AnyAudio = false;
    TrackEnd_t End = kEnd_Finished;

    for (;;)
    {
        uint32_t Cmd = FetchCommands();
        if (Cmd & kCmd_Skip) { End = CommandToEnd(Cmd); break; }
        bool RePause = false;
        if (Cmd & kCmd_Pause)
        {
            const uint32_t Skip = WaitWhilePaused("");
            if (Skip & kCmd_Skip) { End = CommandToEnd(Skip); break; }
            if (Skip & kCmd_Seek) { Cmd |= kCmd_Seek; RePause = true; }
        }
        if (!(Cmd & kCmd_Seek) && OutputReady != NULL && !OutputReady())
        {
            AudioOut_Flush();
            const uint32_t Skip = WaitingToStart ? WaitForHeadphones() : WaitWhilePaused("Headphones disconnected");
            if (Skip & kCmd_Skip) { End = CommandToEnd(Skip); break; }
            if (Skip & kCmd_Seek) Cmd |= kCmd_Seek;     // (and waits again on the next turn)
        }
        if (Cmd & kCmd_Seek)
        {
            portENTER_CRITICAL(&CmdLock);
            const int32_t Delta = SeekDelta;
            SeekDelta = 0;
            if (RePause) PendingCmd |= kCmd_Pause;      // seeking while paused: stay paused
            portEXIT_CRITICAL(&CmdLock);
            // Bytes per second: from the header's length, else the average so far, else the first frame.
            uint32_t Bps = HeaderDuration != 0 ? (uint32_t)(AudioBytes / HeaderDuration)
                         : (Rate != 0 && DecodedFrames >= 2u * Rate) ? (uint32_t)(ConsumedBytes * Rate / DecodedFrames)
                         : FirstKbps * 125u;
            if (Rate != 0 && Delta != 0 && Bps != 0)
            {
                const int64_t Now_s = (int64_t)(DecodedFrames / Rate);
                int64_t Target = Now_s + Delta;
                if (Target < 0) Target = 0;
                if ((long)(Target * Bps) >= AudioBytes - (long)Bps)
                {
                    if (Delta > 0) { End = kEnd_Next; break; }      // past the end: next song
                    Target = 0;
                }
                (void)fseek(pFile, AudioStart + (long)(Target * Bps), SEEK_SET);
                Avail = Pos = 0;
                Eof = false;
                ForceRefill = true;
                Mp3Decoder_Reset(pB->pDec);
                Resampler_Init(&Resampler, Rate * CurSpeed / 1000u, OutRate);
                Seeked = true;
                DecodedFrames = (uint64_t)Target * Rate;
                ConsumedBytes = (uint64_t)Target * Bps;
                AudioOut_Flush();                               // the old position's audio goes
                ShownSeconds = (uint32_t)Target;
                xSemaphoreTake(Lock, portMAX_DELAY);
                Status.Elapsed_s = (uint32_t)Target;
                ++Status.Generation;
                xSemaphoreGive(Lock);
            }
            continue;
        }

        // A clip goes on from the song's start.
        if (Clip != 0 && Eof && Pos >= Avail && AnyAudio)
        {
            (void)fseek(pFile, AudioStart, SEEK_SET);
            Avail = Pos = 0;
            Eof = false;
            ForceRefill = true;
        }

        // Keep the input buffer topped up.
        if (!Eof && (ForceRefill || Avail - Pos < kRefillBelow))
        {
            memmove(pB->In, pB->In + Pos, Avail - Pos);
            Avail -= Pos;
            Pos = 0;
            const int64_t ReadStart = esp_timer_get_time();
            const size_t Read = fread(pB->In + Avail, 1, kInBufBytes - Avail, pFile);
            const int64_t ReadUs = esp_timer_get_time() - ReadStart;
            Speed.ReadUs += ReadUs;
            SongReadUs += ReadUs;
            if (ReadUs > Speed.SlowestReadUs) Speed.SlowestReadUs = ReadUs;
            if (Read == 0)
            {
                Eof = true;
                if (ferror(pFile)) { End = kEnd_Error; break; }
            }
            Avail += Read;
            ForceRefill = false;
        }
        if (Pos >= Avail)
        {
            if (Clip != 0 && AnyAudio && Eof) continue;     // (from the start again, above)
            break;                                          // finished
        }

        mp3dec_frame_info_t Info;
        const int64_t DecodeStart = esp_timer_get_time();
        const int Samples = Mp3Decoder_Decode(pB->pDec, pB->In + Pos, (int)(Avail - Pos), pB->Pcm, &Info);
        Speed.DecodeUs += esp_timer_get_time() - DecodeStart;
        SongDecodeUs += esp_timer_get_time() - DecodeStart;
        if (Info.frame_bytes == 0)
        {
            // Not enough data for a frame, or no frame in a full buffer.
            if (Eof && Clip != 0 && AnyAudio) { Pos = Avail; continue; }
            if (Eof) break;
            if (Pos == 0 && Avail == kInBufBytes) Pos = Avail;   // drop junk
            ForceRefill = true;
            continue;
        }
        Pos += (size_t)Info.frame_bytes;
        if (Samples <= 0 || Info.hz <= 0) continue;     // skipped non-audio data
        ConsumedBytes += (uint64_t)Info.frame_bytes;

        if ((uint32_t)Info.hz != Rate || AudioOut_GetRate() != OutRate || SoundFx_GetSpeed() != CurSpeed)
        {
            if ((uint32_t)Info.hz != Rate)
                printf("MUSIC format %d Hz, %d ch, %d kbps\n", Info.hz, Info.channels, Info.bitrate_kbps);
            Rate = (uint32_t)Info.hz;
            OutRate = AudioOut_GetRate();
            CurSpeed = SoundFx_GetSpeed();
            // SPEED: tape style. Played as if recorded at a different rate,
            // so pitch moves with it; the song's own clock (elapsed time,
            // skimming) is unchanged.
            Resampler_Init(&Resampler, Rate * CurSpeed / 1000u, OutRate);
        }
        if (Info.channels == 1)
        {
            // Mono to stereo in place, back to front.
            for (int k = Samples - 1; k >= 0; --k)
            {
                pB->Pcm[2 * k + 1] = pB->Pcm[k];
                pB->Pcm[2 * k] = pB->Pcm[k];
            }
        }
        AnyAudio = true;
        if (!ClipHeard)
        {
            // Not from a quiet spot: look further on.
            if (++ClipFrames > kClipDrop)
                for (int k = 0; k < Samples * 2; ++k)
                    if (abs(pB->Pcm[k]) > ClipPeak) ClipPeak = abs(pB->Pcm[k]);
            if (ClipFrames < kClipListen) continue;
            if (ClipPeak < kClipQuiet && ++ClipTries < kClipTries)
            {
                At += (kClipTo - kClipFrom) / kClipTries;
                if (At > kClipTo) At -= kClipTo - kClipFrom;
                (void)fseek(pFile, AudioStart + (long)((int64_t)AudioBytes * At / 1000), SEEK_SET);
                Avail = Pos = 0;
                Eof = false;
                ForceRefill = true;
                Mp3Decoder_Reset(pB->pDec);
                ClipFrames = ClipPeak = 0;
                continue;
            }
            for (int k = 0; k < Samples * 2; ++k)       // in the middle of a sound: no click
                pB->Pcm[k] = (int16_t)((int32_t)pB->Pcm[k] * (k / 2) / Samples);
            if (ClipTries > 0) printf("MUSIC clip: quiet spot skipped (%d)\n", ClipTries);
        }
        const int64_t FxStart = esp_timer_get_time();
        if (Learn)
        {
            if (Meter.Rate != Rate) SoundLoudness_Reset(&Meter, Rate);
            SoundLoudness_Add(&Meter, pB->Pcm, (size_t)Samples);
        }
        // Speaker/wired: sound check a little louder (the limiter keeps it
        // under full scale, and the headroom keeps the top of the wheel
        // clean). Bluetooth: a touch lower,
        // and lower with sound check off too (loud songs are at full level).
        const int32_t Gain = !SoundFx_GetSoundCheck()
                             ? (AudioOut_GetSink() == kAudioSink_Bluetooth ? kSoundFx_BluetoothOffTrimCentiDb : 0)
                             : SongGain + (AudioOut_GetSink() != kAudioSink_Fpga ? kSoundFx_BluetoothTrimCentiDb
                                           : AudioOut_HeadphoneJack() ? kSoundFx_WiredBoostCentiDb
                                           : kSoundFx_SpeakerBoostCentiDb);

        SongFxUs += esp_timer_get_time() - FxStart;     // the meter (resampling isn't counted)

        bool Interrupted = false;
        for (int Offset = 0; Offset < Samples && !Interrupted; Offset += kSliceFrames)
        {
            const size_t Frames = (size_t)(Samples - Offset) < kSliceFrames ? (size_t)(Samples - Offset) : kSliceFrames;
            const size_t Produced = Resampler_Process(&Resampler, pB->Pcm + Offset * 2, Frames, pB->Out, kOutFrames);
            const int64_t ProcessStart = esp_timer_get_time();
            SoundFx_ProcessMusic(pB->Out, Produced, OutRate, Gain);     // sound check, equalizer, mono
            SongFxUs += esp_timer_get_time() - ProcessStart;
            const int64_t WaitStart = esp_timer_get_time();
            Interrupted = !WriteOut(pB->Out, Produced);
            Speed.WaitUs += esp_timer_get_time() - WaitStart;
        }

        if (!ClipHeard && !Interrupted)
        {
            ClipHeard = true;
            xSemaphoreTake(Lock, portMAX_DELAY);
            Status.HeardClip = Clip;
            ++Status.Generation;
            xSemaphoreGive(Lock);
        }

        DecodedFrames += (uint64_t)Samples;
        Speed.Frames += (uint64_t)Samples;
        ReportSpeed(&Speed, Rate);
        const uint32_t Seconds = (uint32_t)(DecodedFrames / Rate);
        if (Seconds != ShownSeconds)
        {
            ShownSeconds = Seconds;
            xSemaphoreTake(Lock, portMAX_DELAY);
            Status.Elapsed_s = Seconds;
            // VBR without a header: the length from the average bitrate so far.
            if (HeaderDuration == 0 && Seconds >= 10 && Seconds % 10 == 0 && ConsumedBytes != 0)
                Status.Duration_s = (uint32_t)((uint64_t)(AudioEnd - AudioStart) * DecodedFrames / ConsumedBytes / Rate);
            ++Status.Generation;
            xSemaphoreGive(Lock);
        }

        // SOUND CHECK: measure the next song, a frame of it per frame played
        // (its decoder borrows this one's working memory: ~9 KB in all). If
        // the output starts running dry, slow the measuring down.
        if (ScanNext && Seconds >= kScanStartAfter_s && !Interrupted)
        {
            ScanNext = false;       // one try per song
            const unsigned Free = (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT);
            const unsigned Largest = (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
            if (Free >= kScanMinFree && Largest >= kScanMinBlock)
                pScan = LoudScan_Open(pNextPath, pB->pDec, false, pB->Pcm, kScanExcerpts, kScanSeconds);
            ScanUnderruns = AudioOut_GetUnderruns();
            printf("MUSIC sound check: measuring the next song: %s (free=%u largest=%u)\n",
                   pScan != NULL ? "started" : Free >= kScanMinFree && Largest >= kScanMinBlock ? "couldn't open it"
                                                                                          : "not enough memory",
                   Free, Largest);
        }
        if (pScan != NULL && ++ScanTick % ScanEvery == 0)
        {
            const uint32_t Underruns = AudioOut_GetUnderruns();
            if (Underruns != ScanUnderruns && ScanEvery < 8)
            {
                ScanEvery *= 2;
                printf("MUSIC sound check: measuring slower (every %u frames)\n", ScanEvery);
            }
            ScanUnderruns = Underruns;
            if ((ScanTick & 31) == 0 && heap_caps_get_free_size(MALLOC_CAP_8BIT) < kScanStopBelow)
            {
                printf("MUSIC sound check: memory low, stopped measuring the next song\n");
                FinishScan(&pScan, kScanKeep_s);
            }
            else
            {
                const int64_t ScanStart = esp_timer_get_time();
                const bool More = LoudScan_Step(pScan);
                SongScanUs += esp_timer_get_time() - ScanStart;
                if (!More) FinishScan(&pScan, 1);
            }
        }
    }

    fclose(pFile);
    FinishScan(&pScan, kScanKeep_s);
    const char *pLearned = !Learn ? "already" : End != kEnd_Finished ? "no (not played to the end)"
                         : Seeked ? "no (skimmed)" : "no (too short)";
    if (Learn && SoundFx_GetSoundCheck() && End == kEnd_Finished && !Seeked && Rate != 0 &&
        Meter.Rate != 0 && DecodedFrames >= (uint64_t)kLearnMin_s * Rate)
    {
        const int32_t Db = SoundLoudness_CentiDb(&Meter);
        char t[16];
        pLearned = "no (couldn't write MUSIC/.loudness.txt)";
        if (LoudCache_Store(LOUDNESS_CACHE, Key, Db, true))
        {
            printf("MUSIC sound check: whole song measured, %s dB\n", DbText(Db, t, sizeof(t)));
            pLearned = "yes";
        }
    }
    if (Rate != 0 && DecodedFrames >= Rate)
    {
        // CPU shares are of the song time played (at normal speed).
        const int64_t PlayedUs = (int64_t)(DecodedFrames * 1000000u / Rate);
        printf("MUSIC song stats: %lu s, decode %d%%, read %d%%, sound %d%%, measuring %d%%, dropouts +%lu, "
               "whole-song level saved: %s, stack left %u\n",
               (unsigned long)(DecodedFrames / Rate), (int)(SongDecodeUs * 100 / PlayedUs),
               (int)(SongReadUs * 100 / PlayedUs), (int)(SongFxUs * 100 / PlayedUs),
               (int)(SongScanUs * 100 / PlayedUs), (unsigned long)(AudioOut_GetUnderruns() - SongStartUnderruns),
               SoundFx_GetSoundCheck() ? pLearned : "off", (unsigned)uxTaskGetStackHighWaterMark(NULL));
    }
    if (End == kEnd_Finished && !AnyAudio) End = kEnd_Error;
    return End;
}

// --- Shuffle order --------------------------------------------------------
// A random permutation of 0..N-1 without a table: a small Feistel network
// over the next power of 4, walking the cycle until the result is below N.

static unsigned HalfBits(size_t N)
{
    unsigned Bits = 1;
    while (((size_t)1 << Bits) < N) ++Bits;
    return (Bits + 1) / 2;
}

static uint32_t RoundFn(uint32_t x, uint32_t Key, uint32_t Round)
{
    uint32_t h = (x + 1) * 0x9E3779B1u ^ (Key + Round * 0x85EBCA6Bu);
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    h *= 0x297A2D39u;
    h ^= h >> 15;
    return h;
}

enum { kFeistelRounds = 4 };

static uint32_t Encrypt(uint32_t x, unsigned Half, uint32_t Key)
{
    const uint32_t Mask = (1u << Half) - 1;
    uint32_t L = x >> Half, R = x & Mask;
    for (uint32_t r = 0; r < kFeistelRounds; ++r)
    {
        const uint32_t T = L ^ (RoundFn(R, Key, r) & Mask);
        L = R;
        R = T;
    }
    return (L << Half) | R;
}

static uint32_t Decrypt(uint32_t y, unsigned Half, uint32_t Key)
{
    const uint32_t Mask = (1u << Half) - 1;
    uint32_t L = y >> Half, R = y & Mask;
    for (uint32_t r = kFeistelRounds; r-- > 0;)
    {
        const uint32_t T = R ^ (RoundFn(L, Key, r) & Mask);
        R = L;
        L = T;
    }
    return (L << Half) | R;
}

static size_t Permute(size_t i, size_t N, uint32_t Key)
{
    const unsigned Half = HalfBits(N);
    uint32_t y = Encrypt((uint32_t)i, Half, Key);
    while (y >= N) y = Encrypt(y, Half, Key);
    return y;
}

static size_t Unpermute(size_t y, size_t N, uint32_t Key)
{
    const unsigned Half = HalfBits(N);
    uint32_t x = Decrypt((uint32_t)y, Half, Key);
    while (x >= N) x = Decrypt(x, Half, Key);
    return x;
}

// Index in the queue of the song at play position Pos (Lock held).
static size_t TrackAt(size_t Pos)
{
    if (!QueueShuffled || PlaylistCount < 2) return Pos;
    return Permute((Pos + ShuffleOffset) % PlaylistCount, PlaylistCount, ShuffleKey);
}

// New random order whose first song is First (Lock held).
static void ShuffleFrom(size_t First)
{
    ShuffleKey = esp_random();
    ShuffleOffset = PlaylistCount < 2 ? 0 : Unpermute(First, PlaylistCount, ShuffleKey);
}

// Finds the N-th MP3 (in folder order, as counted by the library scan) in a
// folder. The card is mounted by the player.
static bool NthSong(const char *pDir, size_t N, char *pName, size_t NameSize)
{
    DIR *pD = opendir(pDir);
    if (pD == NULL) return false;
    bool Found = false;
    struct dirent *pEntry;
    while (!Found && (pEntry = readdir(pD)) != NULL)
    {
        if (EntryKind(pDir, pEntry) != kKind_Song) continue;
        if (N-- == 0)
        {
            snprintf(pName, NameSize, "%s", pEntry->d_name);
            Found = true;
        }
    }
    closedir(pD);
    return Found;
}

static char Folder[kPathSize];      // player task only (its stack is small)
static char Name[256];

// Path of the song at play position Pos ("" if there is none, or it can't
// be found). Player task.
static void SongPathAt(size_t Pos, char *pPath, size_t PathSize)
{
    pPath[0] = '\0';
    Folder[0] = '\0';
    size_t InFolder = 0;
    LibraryQueue_t Index = {0};
    size_t InIndex = 0;
    xSemaphoreTake(Lock, portMAX_DELAY);
    if (Pos < PlaylistCount)
    {
        size_t Track = TrackAt(Pos);
        if (FromIndex.Count > 0)
        {
            Index = FromIndex;
            InIndex = Track;
        }
        else if (Playlist != NULL)
        {
            const int n = snprintf(pPath, PathSize, "%s/%s", PlaylistDir, Playlist[Track]);
            if (n < 0 || n >= (int)PathSize) pPath[0] = '\0';
        }
        else
        {
            for (size_t f = 0; f < FolderCount; ++f)
            {
                if (Track < Folders[f].Songs)
                {
                    snprintf(Folder, sizeof(Folder), "%s", Folders[f].pPath);
                    InFolder = Track;
                    break;
                }
                Track -= Folders[f].Songs;
            }
        }
    }
    xSemaphoreGive(Lock);
    if (Index.Count > 0) (void)Library_QueuePath(&Index, InIndex, pPath, PathSize);
    if (Folder[0] != '\0' &&
        (!NthSong(Folder, InFolder, Name, sizeof(Name)) || snprintf(pPath, PathSize, "%s/%s", Folder, Name) >= (int)PathSize))
        pPath[0] = '\0';
}

// On to the next song; after the last one, with repeat, from the top again (in
// a new random order, not starting with the song just played). Lock held.
static void NextPos(void)
{
    if (++PlayPos < PlaylistCount || Repeat == kRepeat_Off || ClipId != 0 || PlaylistCount == 0) return;
    if (QueueShuffled && PlaylistCount > 1)
    {
        const size_t Last = TrackAt(PlaylistCount - 1);
        ShuffleFrom((Last + 1 + esp_random() % (PlaylistCount - 1)) % PlaylistCount);
    }
    PlayPos = 0;
}

// The task was started for the timer's beeps, with no music around. Returns
// true when a song was picked meanwhile, else the task is over.
static bool AlarmOnly(void)
{
    if (MemoryHook != NULL) MemoryHook();
    const bool Ok = AudioOut_EnsureBuffer() == ESP_OK;
    printf("MUSIC alarm%s\n", Ok ? "" : ": not enough memory");
    if (Ok)
    {
        xSemaphoreTake(Lock, portMAX_DELAY);
        snprintf(Status.Title, sizeof(Status.Title), "%s", "Timer");
        Status.Artist[0] = Status.Album[0] = Status.Source[0] = '\0';
        Status.Track = Status.TrackCount = 0;
        Status.Elapsed_s = Status.Duration_s = 0;
        xSemaphoreGive(Lock);
        AlarmAlone = true;
        UpdateStatus(kMusic_Playing, "");
        PlayAlarm();
    }
    xSemaphoreTake(Lock, portMAX_DELAY);
    portENTER_CRITICAL(&CmdLock);
    const bool Load = (PendingCmd & kCmd_Load) != 0;
    AlarmAlone = false;
    if (!Load && PendingCmd != 0) AlarmOn = false;      // stopped from the headphones
    if (!Load) PendingCmd = 0;
    portEXIT_CRITICAL(&CmdLock);
    if (!Load)
    {
        PlayerTask = NULL;
        Status.State = kMusic_Stopped;
        ++Status.Generation;
    }
    xSemaphoreGive(Lock);
    return Load;
}

static void PlayerMain(void *pArg)
{
    if (pArg != NULL && !AlarmOnly())
    {
        vTaskDelete(NULL);
        return;
    }
    Buffers_t *pB = NULL;
    sdmmc_card_t *pCard = NULL;
    bool Mounted = false;
    bool Ready = false;     // card, decoder and audio buffer all in place

    // Picked while the headphones weren't connected: wait for them before
    // taking any memory (Bluetooth needs it to start up and connect).
    if (WaitingToStart && OutputReady != NULL && !OutputReady())
    {
        printf("MUSIC waiting for headphones\n");
        UpdateStatus(kMusic_Paused, "Connecting headphones");
        const TickType_t Since = xTaskGetTickCount();
        const char *pGiveUp = NULL;
        while (!OutputReady())
        {
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(250));
            bool Stop = false;
            portENTER_CRITICAL(&CmdLock);
            if (PendingCmd & kCmd_Stop) { PendingCmd = 0; Stop = true; }
            portEXIT_CRITICAL(&CmdLock);
            if (Stop) { pGiveUp = ""; break; }
            if (xTaskGetTickCount() - Since > pdMS_TO_TICKS(kConnectWait_ms))
            {
                pGiveUp = "Headphones didn't connect";
                break;
            }
        }
        WaitingToStart = false;
        if (pGiveUp != NULL)
        {
            printf("MUSIC gave up waiting for headphones\n");
            UpdateStatus(kMusic_Stopped, pGiveUp);
            goto Exit;
        }
    }
    WaitingToStart = false;

    if (AudioOut_IsVerbose())
        printf("MUSIC start: free=%u largest=%u\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));

    // Mount the card first: its driver makes many small allocations, some of
    // which must be DMA-capable, and it needs them before the decoder's big
    // blocks take the space.
    if (SDCard_Mount(&pCard) != ESP_OK)
    {
        printf("MUSIC SD mount failed: free=%u largest=%u dma=%u\n",
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA));
        UpdateStatus(kMusic_Stopped, "No SD card");
        goto Exit;
    }
    Mounted = true;
    if (AudioOut_IsVerbose()) printf("MUSIC SD mounted: free=%u largest=%u\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));

    if (MemoryHook != NULL) MemoryHook();
    pB = AllocBuffers();
    if (pB == NULL)
    {
        // Right after the headphones connect, the Bluetooth stack is still
        // busy setting up and holds extra memory for a moment. Try once more.
        vTaskDelay(pdMS_TO_TICKS(1500));
        printf("MUSIC retrying: free=%u largest=%u\n",
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        pB = AllocBuffers();
    }
    if (pB == NULL || AudioOut_EnsureBuffer() != ESP_OK)
    {
        printf("MUSIC out of memory (decoder %s): free=%u largest=%u\n",
               pB == NULL ? "failed" : "ok, audio buffer failed",
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        UpdateStatus(kMusic_Stopped, "Not enough memory");
        goto Exit;
    }
    Ready = true;
    if (AudioOut_IsVerbose()) printf("MUSIC buffers ready: free=%u largest=%u\n",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));

    size_t Errors = 0;
Start:
    (void)FetchCommands();      // the Load that (re)started us; PlayPos is set
    Errors = 0;

    for (;;)
    {
        // A song picked meanwhile has already set PlayPos (under Lock).
        portENTER_CRITICAL(&CmdLock);
        PendingCmd &= ~(uint32_t)kCmd_Load;
        portEXIT_CRITICAL(&CmdLock);

        char Path[2 * kPathSize];
        Folder[0] = '\0';
        size_t Count, InFolder = 0, InIndex = 0;
        LibraryQueue_t Index = {0};
        xSemaphoreTake(Lock, portMAX_DELAY);
        Count = PlaylistCount;
        if (PlayPos >= Count)
        {
            xSemaphoreGive(Lock);
            UpdateStatus(kMusic_Stopped, "");
            break;
        }
        size_t Track = TrackAt(PlayPos);
        const uint32_t Clip = ClipId;
        const unsigned At = ClipAt;
        if (FromIndex.Count > 0)
        {
            Index = FromIndex;          // (its path is read below, without Lock)
            InIndex = Track;
            Path[0] = '\0';
            Status.Title[0] = Status.Artist[0] = Status.Album[0] = '\0';
        }
        else if (Playlist != NULL)
        {
            const char *pEntry = Playlist[Track];
            const int PathLength = snprintf(Path, sizeof(Path), "%s/%s", PlaylistDir, pEntry);
            if (PathLength < 0 || PathLength >= (int)sizeof(Path)) Path[0] = '\0';   // fails to open -> skipped
            TitleFromName(pEntry, Status.Title, sizeof(Status.Title));
            Status.Artist[0] = Status.Album[0] = '\0';
        }
        else
        {
            // Library queue: which folder, then which song in it (looked up below).
            for (size_t f = 0; f < FolderCount; ++f)
            {
                if (Track < Folders[f].Songs)
                {
                    snprintf(Folder, sizeof(Folder), "%s", Folders[f].pPath);
                    InFolder = Track;
                    break;
                }
                Track -= Folders[f].Songs;
            }
            Path[0] = '\0';
            Status.Title[0] = Status.Artist[0] = Status.Album[0] = '\0';
        }
        Status.Track = (uint16_t)(PlayPos + 1);
        Status.TrackCount = (uint16_t)Count;
        Status.Elapsed_s = 0;
        Status.Duration_s = 0;
        Status.State = kMusic_Playing;
        ++Status.Generation;
        xSemaphoreGive(Lock);

        if (Index.Count > 0 && Library_QueuePath(&Index, InIndex, Path, sizeof(Path)) && Clip == 0)
        {
            xSemaphoreTake(Lock, portMAX_DELAY);
            TitleFromName(Path, Status.Title, sizeof(Status.Title));
            ++Status.Generation;
            xSemaphoreGive(Lock);
        }
        if (Folder[0] != '\0')
        {
            if (NthSong(Folder, InFolder, Name, sizeof(Name)) &&
                snprintf(Path, sizeof(Path), "%s/%s", Folder, Name) < (int)sizeof(Path))
            {
                xSemaphoreTake(Lock, portMAX_DELAY);
                TitleFromName(Name, Status.Title, sizeof(Status.Title));
                ++Status.Generation;
                xSemaphoreGive(Lock);
            }
            else Path[0] = '\0';     // the card changed since the scan: skipped
        }

        // The next song, for sound check to measure meanwhile.
        char *pNext = NULL;
        if (SoundFx_GetSoundCheck() && (pNext = malloc(2 * kPathSize)) != NULL)
        {
            xSemaphoreTake(Lock, portMAX_DELAY);
            const size_t After = Repeat == kRepeat_One ? PlayPos
                                 : Repeat == kRepeat_All && PlayPos + 1 >= Count && !QueueShuffled ? 0 : PlayPos + 1;
            xSemaphoreGive(Lock);
            SongPathAt(After, pNext, 2 * kPathSize);
        }

        printf("MUSIC playing %s\n", Path);
        AudioOut_SetActive(true);
        const TrackEnd_t End = PlayFile(pB, Path, pNext, Clip, At);
        free(pNext);
        printf("MUSIC track ended: %d (0=done 1=next 2=prev 3=stop 4=load 5=error) underruns=%lu\n",
               End, (unsigned long)AudioOut_GetUnderruns());

        if (End == kEnd_Stop)
        {
            UpdateStatus(kMusic_Stopped, StopMessage);
            StopMessage = "";
            break;
        }
        if (End == kEnd_Next || End == kEnd_Prev || End == kEnd_Load) AudioOut_Flush();

        bool GiveUp = false;
        xSemaphoreTake(Lock, portMAX_DELAY);
        portENTER_CRITICAL(&CmdLock);
        const bool Loaded = (PendingCmd & kCmd_Load) != 0;     // PlayPos already points at the new song
        portEXIT_CRITICAL(&CmdLock);
        if (End == kEnd_Load || Loaded)
        {
            Errors = 0;
        }
        else if (End == kEnd_Prev)
        {
            if (Status.Elapsed_s >= kRestartInsteadOfPrev_s) { }
            else if (PlayPos > 0) --PlayPos;
            else if (Repeat != kRepeat_Off && PlaylistCount > 0) PlayPos = PlaylistCount - 1;
        }
        else if (End == kEnd_Error)
        {
            GiveUp = ++Errors >= Count;
            Status.BadClip = Clip != 0;
            NextPos();
        }
        else    // finished or next
        {
            Errors = 0;
            if (End == kEnd_Next || Repeat != kRepeat_One || ClipId != 0) NextPos();
        }
        xSemaphoreGive(Lock);

        if (End == kEnd_Error)
        {
            ESP_LOGW(TAG, "could not play %s", Path);
            if (GiveUp)
            {
                UpdateStatus(kMusic_Stopped, "Could not play files");
                goto Exit;
            }
            UpdateStatus(kMusic_Playing, "Skipped a bad file");
        }
    }

Exit:
    AudioOut_SetActive(false);
    AudioOut_Flush();

    // A new song may have been chosen while we were finishing. PlayIndex sets
    // the Load flag while holding Lock, so checking it under Lock here means
    // the request is either seen now or made after PlayerTask reads NULL (and
    // then PlayIndex starts a fresh task).
    xSemaphoreTake(Lock, portMAX_DELAY);
    portENTER_CRITICAL(&CmdLock);
    const bool Restart = Ready && (PendingCmd & kCmd_Load) != 0;
    portEXIT_CRITICAL(&CmdLock);
    if (!Restart)
    {
        PlayerTask = NULL;
        Status.State = kMusic_Stopped;
        Status.EndedClip = ClipId;
        ++Status.Generation;
    }
    xSemaphoreGive(Lock);
    if (Restart) goto Start;

    if (Mounted) (void)SDCard_Unmount(pCard);
    FreeBuffers(pB);
    printf("MUSIC stopped: free=%u stack left=%u\n", (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
           (unsigned)uxTaskGetStackHighWaterMark(NULL));
    vTaskDelete(NULL);
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
esp_err_t MusicPlayer_Init(MusicOutputReadyFn_t Ready)
{
    if (Lock != NULL) return ESP_OK;
    OutputReady = Ready;
    nvs_handle_t Handle;
    if (nvs_open(kNvsNamespace, NVS_READONLY, &Handle) == ESP_OK)
    {
        uint8_t v;
        if (nvs_get_u8(Handle, kNvsKeyShuffle, &v) == ESP_OK) ShuffleOn = v != 0;
        if (nvs_get_u8(Handle, kNvsKeyRepeat, &v) == ESP_OK && v < kNumRepeats) Repeat = (MusicRepeat_t)v;
        QueueShuffled = ShuffleOn;
        nvs_close(Handle);
    }
    Status.Shuffle = ShuffleOn;
    Lock = xSemaphoreCreateMutex();
    return Lock != NULL ? ESP_OK : ESP_ERR_NO_MEM;
}

static void FreeList(char **ppEntries, size_t Count)
{
    if (ppEntries == NULL) return;
    for (size_t k = 0; k < Count; ++k) free(ppEntries[k]);
    free(ppEntries);
}

// Lock held.
static bool FoldersPacked;     // Folders came from PackFolders (one block)

static void FreeFolders(Folder_t *pFolders, size_t Count, bool Packed)
{
    if (pFolders == NULL) return;
    // A packed list is one block: its paths live inside it.
    if (!Packed)
        for (size_t k = 0; k < Count; ++k) free(pFolders[k].pPath);
    free(pFolders);
}

// Copies the scanned folders into one block sized to fit: the scan's
// 256-entry table and one small block per path otherwise stay scattered over
// RAM while the songs play, which Bluetooth (which needs larger free blocks)
// suffers from. Returns NULL if there's no room; the original stays valid.
static Folder_t *PackFolders(const Folder_t *pFolders, size_t Count)
{
    size_t Text = 0;
    for (size_t k = 0; k < Count; ++k) Text += strlen(pFolders[k].pPath) + 1;
    Folder_t *pPacked = malloc(sizeof(Folder_t) * Count + Text);
    if (pPacked == NULL) return NULL;
    char *pText = (char *)(pPacked + Count);
    for (size_t k = 0; k < Count; ++k)
    {
        const size_t n = strlen(pFolders[k].pPath) + 1;
        memcpy(pText, pFolders[k].pPath, n);
        pPacked[k].pPath = pText;
        pPacked[k].Songs = pFolders[k].Songs;
        pText += n;
    }
    return pPacked;
}

static void FreePlaylist(void)
{
    if (Playlist != NULL) FreeList(Playlist, PlaylistCount);
    Playlist = NULL;
    FreeFolders(Folders, FolderCount, FoldersPacked);
    Folders = NULL;
    FoldersPacked = false;
    FolderCount = 0;
    FromIndex.Count = 0;
    ClipId = 0;
    Library_SetQueueSlot(-1);
    PlaylistCount = 0;
    PlayPos = 0;
}

static void SaveSetting(const char *pKey, uint8_t Value)
{
    nvs_handle_t Handle;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &Handle) == ESP_OK)
    {
        (void)nvs_set_u8(Handle, pKey, Value);
        (void)nvs_commit(Handle);
        nvs_close(Handle);
    }
}

// Starts (or redirects) the player for the queue just set up. Lock held.
static BaseType_t StartTask(bool Alarm)
{
    // FreeRTOS fills in the handle before the new task can run, and the
    // task cannot reach its exit path without taking Lock, which we hold.
    static char ForAlarm;
    const BaseType_t Created = xTaskCreatePinnedToCore(PlayerMain, "music", kTaskStack, Alarm ? &ForAlarm : NULL,
                                                       kTaskPriority, &PlayerTask, kTaskCore);
    if (Created != pdPASS) PlayerTask = NULL;
    return Created;
}

static BaseType_t StartQueue(bool NotConnected, const char *pSource)
{
    snprintf(Status.Source, sizeof(Status.Source), "%s", pSource != NULL ? pSource : "");
    Status.Message[0] = '\0';
    Status.BadClip = false;
    if (NotConnected)
    {
        WaitingToStart = true;
        snprintf(Status.Message, sizeof(Status.Message), "%s", "Connecting headphones");
    }
    ++Status.Generation;

    // Flag the load while still holding Lock (see the exit path in PlayerMain).
    portENTER_CRITICAL(&CmdLock);
    PendingCmd |= kCmd_Load;
    portEXIT_CRITICAL(&CmdLock);

    if (PlayerTask != NULL)
    {
        xTaskNotifyGive(PlayerTask);
        return pdPASS;
    }
    return StartTask(false);
}

const char *MusicPlayer_CatalogDir(void)
{
    return CatalogDir;
}

// Starts the queue just set up (PlaylistCount songs) at song Start. Lock held.
static BaseType_t StartQueueAt(size_t Start, bool NotConnected, const char *pSource, bool Shuffle)
{
    QueueOwnShuffle = Shuffle;
    QueueShuffled = Shuffle || ShuffleOn;
    Status.Shuffle = QueueShuffled;
    if (QueueShuffled)
    {
        ShuffleFrom(Start == MUSIC_START_ANY ? esp_random() % PlaylistCount : Start);
        PlayPos = 0;
    }
    else
    {
        PlayPos = Start == MUSIC_START_ANY ? 0 : Start;
    }
    return StartQueue(NotConnected, pSource);
}

esp_err_t MusicPlayer_PlayLibrary(const LibraryQueue_t *pQueue, size_t Start, const char *pSource, bool Shuffle)
{
    if (Lock == NULL || pQueue == NULL || pQueue->Count == 0 || pQueue->Count > UINT16_MAX ||
        (Start != MUSIC_START_ANY && Start >= pQueue->Count)) return ESP_ERR_INVALID_ARG;
    const bool NotConnected = OutputReady != NULL && !OutputReady();

    xSemaphoreTake(Lock, portMAX_DELAY);
    FreePlaylist();
    FromIndex = *pQueue;
    PlaylistCount = pQueue->Count;
    Library_SetQueueSlot(pQueue->Slot);
    const BaseType_t Created = StartQueueAt(Start, NotConnected, pSource, Shuffle);
    xSemaphoreGive(Lock);

    if (Created != pdPASS)
    {
        UpdateStatus(kMusic_Stopped, "Not enough memory");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t MusicPlayer_PlayClip(const LibraryQueue_t *pQueue, unsigned PerMille, uint32_t *pClip)
{
    if (Lock == NULL || pQueue == NULL || pQueue->Count != 1) return ESP_ERR_INVALID_ARG;
    const bool NotConnected = OutputReady != NULL && !OutputReady();
    xSemaphoreTake(Lock, portMAX_DELAY);
    FreePlaylist();
    FromIndex = *pQueue;
    PlaylistCount = 1;
    Library_SetQueueSlot(pQueue->Slot);
    if (++LastClip == 0) ++LastClip;
    *pClip = ClipId = LastClip;
    ClipAt = PerMille;
    QueueOwnShuffle = QueueShuffled = Status.Shuffle = false;
    const BaseType_t Created = StartQueue(NotConnected, "");
    xSemaphoreGive(Lock);
    if (Created == pdPASS) return ESP_OK;
    UpdateStatus(kMusic_Stopped, "Not enough memory");
    return ESP_ERR_NO_MEM;
}

esp_err_t MusicPlayer_PlayList(const char *pPrefix, char **ppEntries, size_t Count, size_t Start,
                               const char *pSource, bool Shuffle)
{
    if (Lock == NULL || pPrefix == NULL || ppEntries == NULL || Count == 0 || Count > UINT16_MAX ||
        (Start != MUSIC_START_ANY && Start >= Count))
    {
        FreeList(ppEntries, Count);
        return ESP_ERR_INVALID_ARG;
    }
    // Not connected yet: the player waits for the headphones (see PlayerMain)
    // while the audio backend turns Bluetooth on and connects them.
    const bool NotConnected = OutputReady != NULL && !OutputReady();

    xSemaphoreTake(Lock, portMAX_DELAY);
    // The player task copies a track's path under Lock before using it, so
    // swapping the list here is safe even mid-song.
    FreePlaylist();
    Playlist = ppEntries;
    PlaylistCount = Count;
    snprintf(PlaylistDir, sizeof(PlaylistDir), "%s", pPrefix);
    const BaseType_t Created = StartQueueAt(Start, NotConnected, pSource, Shuffle);
    xSemaphoreGive(Lock);

    if (Created != pdPASS)
    {
        UpdateStatus(kMusic_Stopped, "Not enough memory");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t MusicPlayer_ShuffleFolder(const char *pDir, size_t *pSongs)
{
    const bool All = pDir == NULL || strcmp(pDir, MUSIC_ROOT) == 0;
    if (All) pDir = MUSIC_ROOT;
    if (pSongs != NULL) *pSongs = 0;
    if (Lock == NULL) return ESP_ERR_INVALID_STATE;
    const bool NotConnected = OutputReady != NULL && !OutputReady();

    sdmmc_card_t *pCard = NULL;
    esp_err_t Result = SDCard_Mount(&pCard);
    if (Result != ESP_OK) return Result;

    // The folder and every folder in it, breadth first, with their MP3 counts.
    Folder_t *pFolders = calloc(kMaxFolders, sizeof(Folder_t));
    size_t Count = 0, Songs = 0;
    if (pFolders == NULL || (pFolders[0].pPath = strdup(pDir)) == NULL) Result = ESP_ERR_NO_MEM;
    else Count = 1;
    for (size_t k = 0; Result == ESP_OK && k < Count; ++k)
    {
        DIR *pOpen = opendir(pFolders[k].pPath);
        if (pOpen == NULL) continue;
        struct dirent *pEntry;
        while ((pEntry = readdir(pOpen)) != NULL)
        {
            const int Kind = EntryKind(pFolders[k].pPath, pEntry);
            if (Kind == kKind_Song && Songs < kMaxAllSongs)
            {
                ++pFolders[k].Songs;
                ++Songs;
            }
            else if (Kind == kKind_Folder && Count < kMaxFolders)
            {
                char Path[kPathSize];
                const int n = snprintf(Path, sizeof(Path), "%s/%s", pFolders[k].pPath, pEntry->d_name);
                if (n <= 0 || n >= (int)sizeof(Path)) continue;
                if ((pFolders[Count].pPath = strdup(Path)) == NULL)
                {
                    Result = ESP_ERR_NO_MEM;
                    break;
                }
                ++Count;
            }
        }
        closedir(pOpen);
    }
    Result = Result == ESP_OK ? SDCard_Unmount(pCard) : (SDCard_Unmount(pCard), Result);
    if (Result == ESP_OK && Songs == 0) Result = ESP_ERR_NOT_FOUND;
    if (Result != ESP_OK)
    {
        FreeFolders(pFolders, Count, false);
        return Result;
    }

    Folder_t *const pPacked = PackFolders(pFolders, Count);
    if (pPacked != NULL)
    {
        FreeFolders(pFolders, Count, false);
        pFolders = pPacked;
    }

    xSemaphoreTake(Lock, portMAX_DELAY);
    FreePlaylist();
    Folders = pFolders;
    FoldersPacked = pPacked != NULL;
    FolderCount = Count;
    PlaylistCount = Songs;
    snprintf(PlaylistDir, sizeof(PlaylistDir), "%s", MUSIC_ROOT);
    QueueOwnShuffle = true;
    QueueShuffled = true;
    Status.Shuffle = true;
    ShuffleFrom(esp_random() % Songs);
    PlayPos = 0;
    const BaseType_t Created = StartQueue(NotConnected, All ? "All songs" : strrchr(pDir, '/') != NULL ? strrchr(pDir, '/') + 1 : pDir);
    xSemaphoreGive(Lock);

    if (Created != pdPASS)
    {
        UpdateStatus(kMusic_Stopped, "Not enough memory");
        return ESP_ERR_NO_MEM;
    }
    if (pSongs != NULL) *pSongs = Songs;
    printf("MUSIC shuffling %u songs in %u folders\n", (unsigned)Songs, (unsigned)Count);
    return ESP_OK;
}

esp_err_t MusicPlayer_PlayIndex(size_t Index)
{
    if (Index >= CatalogCount || Catalog[Index].Directory) return ESP_ERR_INVALID_ARG;

    // Copy this folder's files into a new list.
    size_t Files = 0;
    for (size_t k = 0; k < CatalogCount; ++k) Files += Catalog[k].Directory ? 0 : 1;
    char **pList = calloc(Files, sizeof(char *));
    if (pList == NULL) return ESP_ERR_NO_MEM;
    size_t n = 0, Start = 0;
    for (size_t k = 0; k < CatalogCount; ++k)
    {
        if (Catalog[k].Directory) continue;
        if (k == Index) Start = n;
        pList[n] = strdup(ENTRY_NAME(&Catalog[k]));
        if (pList[n] == NULL)
        {
            FreeList(pList, n);
            return ESP_ERR_NO_MEM;
        }
        ++n;
    }
    const char *pSlash = strrchr(CatalogDir, '/');
    return MusicPlayer_PlayList(CatalogDir, pList, Files, Start, pSlash != NULL ? pSlash + 1 : CatalogDir, false);
}

// Lock held.
static void ApplyQueueShuffle(bool On)
{
    if (On != QueueShuffled)
    {
        // Keep the current song where it is; shuffle (or unshuffle) the rest.
        const size_t Current = PlayPos < PlaylistCount ? TrackAt(PlayPos) : 0;
        QueueShuffled = On;
        if (PlaylistCount > 0)
        {
            if (On)
            {
                ShuffleFrom(Current);
                PlayPos = 0;
            }
            else
            {
                PlayPos = Current;
            }
            Status.Track = (uint16_t)(PlayPos + 1);
        }
        Status.Shuffle = On;
        ++Status.Generation;
    }
}

void MusicPlayer_SetShuffle(bool On)
{
    if (Lock == NULL) return;
    xSemaphoreTake(Lock, portMAX_DELAY);
    ShuffleOn = On;
    if (!QueueOwnShuffle) ApplyQueueShuffle(On);
    xSemaphoreGive(Lock);
    SaveSetting(kNvsKeyShuffle, On ? 1 : 0);
}

void MusicPlayer_SetQueueShuffle(bool On)
{
    if (Lock == NULL) return;
    xSemaphoreTake(Lock, portMAX_DELAY);
    const bool Own = QueueOwnShuffle;
    if (Own) ApplyQueueShuffle(On);
    xSemaphoreGive(Lock);
    if (!Own) MusicPlayer_SetShuffle(On);
}

bool MusicPlayer_GetShuffle(void)
{
    return ShuffleOn;
}

MusicRepeat_t MusicPlayer_GetRepeat(void)
{
    return Repeat;
}

void MusicPlayer_SetRepeat(MusicRepeat_t Mode)
{
    if (Lock == NULL || Mode >= kNumRepeats) return;
    xSemaphoreTake(Lock, portMAX_DELAY);
    Repeat = Mode;
    ++Status.Generation;
    xSemaphoreGive(Lock);
    SaveSetting(kNvsKeyRepeat, (uint8_t)Mode);
}

void MusicPlayer_SetMessage(const char *pMessage)
{
    if (Lock == NULL) return;
    xSemaphoreTake(Lock, portMAX_DELAY);
    snprintf(Status.Message, sizeof(Status.Message), "%s", pMessage != NULL ? pMessage : "");
    ++Status.Generation;
    xSemaphoreGive(Lock);
}

void MusicPlayer_GetStatus(MusicStatus_t *pStatus)
{
    if (pStatus == NULL) return;
    if (Lock == NULL) { memset(pStatus, 0, sizeof(*pStatus)); return; }     // not started: stopped
    xSemaphoreTake(Lock, portMAX_DELAY);
    *pStatus = Status;
    pStatus->Waiting = WaitingToStart;
    xSemaphoreGive(Lock);
}

bool MusicPlayer_KeepAlarm(void)
{
    if (!AlarmOn || Lock == NULL) return false;
    xSemaphoreTake(Lock, portMAX_DELAY);
    if (PlayerTask == NULL)
    {
        portENTER_CRITICAL(&CmdLock);
        PendingCmd = 0;                 // (nothing left over from the last song)
        portEXIT_CRITICAL(&CmdLock);
        (void)StartTask(true);
    }
    else
    {
        // Music that plays is paused, and stays so after the alarm.
        if (!AlarmAlone && Status.State == kMusic_Playing)
        {
            portENTER_CRITICAL(&CmdLock);
            PendingCmd |= kCmd_Pause;
            portEXIT_CRITICAL(&CmdLock);
        }
        xTaskNotifyGive(PlayerTask);    // (paused: it's waiting)
    }
    xSemaphoreGive(Lock);
    return true;
}

bool MusicPlayer_IsAlarmOn(void) { return AlarmOn; }
bool MusicPlayer_IsAlarmAlone(void) { return AlarmAlone; }

void MusicPlayer_SetAlarm(bool On)
{
    AlarmOn = On;
    if (On) (void)MusicPlayer_KeepAlarm();
    else AudioOut_SetSpeakerAlarm(false);       // at once (audio_backend turns it on)
}

void MusicPlayer_Pause(void)  { if (PlayerTask != NULL) SendCommand(kCmd_Pause); }
void MusicPlayer_Resume(void) { if (PlayerTask != NULL) SendCommand(kCmd_Resume); }
void MusicPlayer_Next(void)   { if (PlayerTask != NULL && ClipId == 0) SendCommand(kCmd_Next); }
void MusicPlayer_Previous(void) { if (PlayerTask != NULL && ClipId == 0) SendCommand(kCmd_Prev); }
void MusicPlayer_Stop(void)   { if (PlayerTask != NULL) SendCommand(kCmd_Stop); }

void MusicPlayer_Seek(int Seconds)
{
    if (PlayerTask == NULL || Seconds == 0 || ClipId != 0) return;
    portENTER_CRITICAL(&CmdLock);
    SeekDelta += Seconds;
    portEXIT_CRITICAL(&CmdLock);
    SendCommand(kCmd_Seek);
}

void MusicPlayer_TogglePause(void)
{
    MusicStatus_t S;
    MusicPlayer_GetStatus(&S);
    if (S.State == kMusic_Playing) MusicPlayer_Pause();
    else if (S.State == kMusic_Paused) MusicPlayer_Resume();
}

// ---------------------------------------------------------------------------
// Console: "music ls|cd <n>|up|play <n>|pause|resume|next|prev|stop|status"
// ---------------------------------------------------------------------------
static void PrintStatus(void)
{
    static const char *States[] = {"stopped", "playing", "paused"};
    MusicStatus_t S;
    MusicPlayer_GetStatus(&S);
    printf("{\"state\":\"%s\",\"title\":\"%s\",\"track\":%u,\"tracks\":%u,\"elapsed\":%lu,"
           "\"source\":\"%s\",\"shuffle\":%s,"
           "\"message\":\"%s\",\"volume\":%u,\"underruns\":%lu,"
           "\"heap_free\":%u,\"heap_min\":%u,\"heap_largest\":%u}\n",
           States[S.State], S.Title, S.Track, S.TrackCount, (unsigned long)S.Elapsed_s,
           S.Source, S.Shuffle ? "true" : "false", S.Message, AudioOut_GetVolume(), (unsigned long)AudioOut_GetUnderruns(),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
}

static int MusicCommand(int argc, char **argv)
{
    const char *pVerb = argc > 1 ? argv[1] : "status";
    const size_t Arg = argc > 2 ? (size_t)atoi(argv[2]) : 0;
    size_t Count = 0, Selected = 0;
    esp_err_t Result = ESP_OK;

    if (strcmp(pVerb, "ls") == 0) Result = MusicPlayer_OpenCatalog(&Count);
    else if (strcmp(pVerb, "cd") == 0) Result = MusicPlayer_Enter(Arg, &Count);
    else if (strcmp(pVerb, "up") == 0) Result = MusicPlayer_Parent(&Count, &Selected);
    else if (strcmp(pVerb, "play") == 0) Result = MusicPlayer_PlayIndex(Arg);
    else if (strcmp(pVerb, "pause") == 0) MusicPlayer_Pause();
    else if (strcmp(pVerb, "resume") == 0) MusicPlayer_Resume();
    else if (strcmp(pVerb, "next") == 0) MusicPlayer_Next();
    else if (strcmp(pVerb, "prev") == 0) MusicPlayer_Previous();
    else if (strcmp(pVerb, "stop") == 0) MusicPlayer_Stop();
    else if (strcmp(pVerb, "vol") == 0 && argc > 2) AudioOut_SetVolume((uint8_t)Arg);
    else if (strcmp(pVerb, "shuffle") == 0 && argc > 2) MusicPlayer_SetShuffle(strcmp(argv[2], "on") == 0);
    else if (strcmp(pVerb, "all") == 0) Result = MusicPlayer_ShuffleFolder(NULL, NULL);
    else if (strcmp(pVerb, "debug") == 0 && argc > 2)
    {
        AudioOut_SetVerbose(strcmp(argv[2], "on") == 0);
        printf("music debug %s\n", AudioOut_IsVerbose() ? "on" : "off");
        return 0;
    }
    else if (strcmp(pVerb, "tags") == 0)
    {
        // What the tags really say, byte by byte: "music tags <n>" (n from
        // "music ls"). For a folder: the albums of its first songs.
        if (argc < 3 || (size_t)atoi(argv[2]) >= CatalogCount)
        {
            printf("usage: music tags <n>   (n from \"music ls\")\n");
            return 1;
        }
        const Entry_t *e = &Catalog[atoi(argv[2])];
        char Path[kPathSize];
        if (snprintf(Path, sizeof(Path), "%s/%s", CatalogDir, ENTRY_NAME(e)) >= (int)sizeof(Path))
        {
            printf("path too long\n");
            return 1;
        }
        sdmmc_card_t *pCard = NULL;
        Id3Tags_t *pTags = malloc(sizeof(Id3Tags_t));
        if (pTags == NULL || SDCard_Mount(&pCard) != ESP_OK)
        {
            printf("no SD card or no memory\n");
            free(pTags);
            return 1;
        }
        if (e->Directory)
        {
            printf("folder %s, shown as: %s\n", Path, ENTRY_TITLE(e) != NULL ? ENTRY_TITLE(e) : "(its own name)");
            DIR *pD = opendir(Path);
            struct dirent *pEntry;
            size_t Songs = 0;
            while (pD != NULL && Songs < 3 && (pEntry = readdir(pD)) != NULL)
            {
                if (EntryKind(Path, pEntry) != kKind_Song) continue;
                char Song[kPathSize];
                if (snprintf(Song, sizeof(Song), "%s/%s", Path, pEntry->d_name) >= (int)sizeof(Song)) continue;
                ++Songs;
                const bool Any = Id3_ReadPath(Song, pTags, false);
                printf(" %s: %s\n", pEntry->d_name, Any ? "" : "no ID3v2 tag");
                if (Any) PrintField("  album", pTags->Album);
            }
            if (pD != NULL) closedir(pD);
        }
        else
        {
            const bool Any = Id3_ReadPath(Path, pTags, true);
            printf("%s: %s\n", Path, Any ? "" : "no tags");
            PrintField(" title", pTags->Title);
            PrintField(" artist", pTags->Artist);
            PrintField(" album", pTags->Album);
            printf(" track %u, disc %u\n", pTags->Track, pTags->Disc);
        }
        (void)SDCard_Unmount(pCard);
        free(pTags);
        return 0;
    }
    else if (strcmp(pVerb, "mem") == 0)
    {
        // Measures what mounting the SD card costs, without playing anything.
        printf("MEM before mount: free=%u largest=%u\n",
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        sdmmc_card_t *pCard = NULL;
        Result = SDCard_Mount(&pCard);
        printf("MEM mounted (%s): free=%u largest=%u\n", esp_err_to_name(Result),
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        if (Result == ESP_OK) (void)SDCard_Unmount(pCard);
        printf("MEM after unmount: free=%u largest=%u\n",
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    }
    else if (strcmp(pVerb, "sound") == 0)
    {
        // SOUND settings (not saved from here: use the menu for that).
        if (argc > 3 && strcmp(argv[2], "check") == 0)
            SoundFx_SetSoundCheckMode(strcmp(argv[3], "off") == 0 ? kSoundCheck_Off
                                      : strcmp(argv[3], "music") == 0 ? kSoundCheck_MusicOnly : kSoundCheck_All);
        else if (argc > 3 && strcmp(argv[2], "eq") == 0) SoundFx_SetEq((SoundEq_t)atoi(argv[3]));
        else if (argc > 3 && strcmp(argv[2], "mono") == 0) SoundFx_SetMono(strcmp(argv[3], "on") == 0);
        else if (argc > 3 && strcmp(argv[2], "speed") == 0) SoundFx_SetSpeed((uint16_t)(atof(argv[3]) * 10.0 + 0.5));
        printf("SOUND check=%s (game level %+ld cB) eq=%s mono=%s speed=%u.%u%%\n",
               SoundFx_SoundCheckName(SoundFx_GetSoundCheckMode()), (long)SoundFx_GameGainCentiDb(),
               SoundFx_EqName(SoundFx_GetEq()), SoundFx_GetMono() ? "on" : "off", (unsigned)SoundFx_GetSpeed() / 10, (unsigned)SoundFx_GetSpeed() % 10);
    }
    else if (strcmp(pVerb, "status") != 0)
    {
        printf("usage: music ls|cd <n>|up|play <n>|pause|resume|next|prev|stop|vol <0-16>|shuffle on|off|all|status|tags <n>|mem|debug on|off|sound [check|eq|mono|speed <v>]\n");
        return 1;
    }

    if (Result != ESP_OK)
    {
        printf("{\"error\":\"%s\"}\n", esp_err_to_name(Result));
        return 1;
    }
    if (strcmp(pVerb, "ls") == 0 || strcmp(pVerb, "cd") == 0 || strcmp(pVerb, "up") == 0)
    {
        printf("%s\n", CatalogDir);
        for (size_t k = 0; k < CatalogCount; ++k)
        {
            printf("%3u %s%s\n", (unsigned)k, ENTRY_NAME(&Catalog[k]), Catalog[k].Directory ? "/" : "");
        }
        return 0;
    }
    PrintStatus();
    return 0;
}

esp_err_t MusicPlayer_RegisterConsoleCommand(void)
{
    const esp_console_cmd_t Command = {
        .command = "music",
        .help = "MP3 player: ls|cd <n>|up|play <n>|pause|resume|next|prev|stop|vol <0-16>|shuffle on|off|all|status|sound",
        .hint = NULL,
        .func = MusicCommand,
        .argtable = NULL,
    };
    return esp_console_cmd_register(&Command);
}
