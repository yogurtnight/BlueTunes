// The player's clips (the song quiz) and that whole songs still play as
// before. The decoder is a stand-in that reads made-up 100-byte frames; the
// player task runs inside Run(), and every block of sound moves the story on.
#include "../../main/music_player.c"
#undef printf
#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

enum { kFrame = 100, kSamples = 1152 };
static int Decoded;                     // the frame last decoded
static int SinceReset;
struct Mp3Decoder { int Unused; };
Mp3Decoder_t *Mp3Decoder_Create(void) { return calloc(1, sizeof(Mp3Decoder_t)); }
void Mp3Decoder_Destroy(Mp3Decoder_t *p) { free(p); }
void Mp3Decoder_Reset(Mp3Decoder_t *p) { SinceReset = 0; }
void Mp3Decoder_Usage(const Mp3Decoder_t *p, uint32_t *a, uint32_t *b) { *a = *b = 0; }
int Mp3Decoder_Decode(Mp3Decoder_t *p, const uint8_t *pIn, int Bytes, int16_t *pPcm, mp3dec_frame_info_t *pInfo)
{
    memset(pInfo, 0, sizeof(*pInfo));
    int Skip = 0;
    while (Skip < Bytes && pIn[Skip] != 0xAA) ++Skip;
    if (Bytes - Skip < kFrame) return 0;
    const uint8_t *f = pIn + Skip;
    pInfo->frame_bytes = Skip + kFrame; pInfo->hz = 44100; pInfo->channels = 2; pInfo->bitrate_kbps = 128;
    Decoded = f[2] * 128 + f[3];
    const int Level = SinceReset++ < 2 ? 0 : f[1] * 100;
    for (int k = 0; k < kSamples; ++k) pPcm[2 * k] = pPcm[2 * k + 1] = (int16_t)(k & 32 ? Level : -Level);
    return kSamples;
}
LoudScan_t *LoudScan_Open(const char *a, Mp3Decoder_t *b, bool c, int16_t *d, unsigned e, unsigned f) { return NULL; }
bool LoudScan_Step(LoudScan_t *p) { return false; }
int32_t LoudScan_Result(const LoudScan_t *p, uint32_t *s) { return INT32_MIN; }
void LoudScan_Close(LoudScan_t *p) {}
uint32_t LoudScan_Key(const LoudScan_t *p) { return 0; }
void LoudCache_Lookup(const char *a, LoudCacheEntry_t *e, unsigned n) { for (unsigned k = 0; k < n; ++k) { e[k].CentiDb = INT32_MIN; e[k].Whole = false; } }
static int Stored;
bool LoudCache_Store(const char *a, uint32_t k, int32_t d, bool w) { ++Stored; return true; }

static int SlotUsed;
void Library_SetQueueSlot(int Slot) { SlotUsed = Slot; }
bool Library_QueuePath(const LibraryQueue_t *q, size_t Index, char *pPath, size_t Size)
{
    if (Index >= q->Count) { pPath[0] = 0; return false; }
    snprintf(pPath, Size, "clip%u.mp3", (unsigned)(q->Order + Index));
    return true;
}

// The task and its surroundings
static void (*Task)(void *);
static void *TaskArg;
static bool OutputOk = true;
static int Blocks, FirstFrame = -1, LastFrame, PeakOut, FirstPeak;
static void (*Story)(void);
static uint32_t Tick;
int64_t esp_timer_get_time(void) { return Tick * 1000ll; }
TickType_t xTaskGetTickCount(void) { return Tick; }
uint32_t ulTaskNotifyTake(int a, TickType_t t) { Tick += t; if (Story != NULL) Story(); return 0; }
static bool OnSpeaker, Moving;
void vTaskDelay(TickType_t t) { Tick += t; if (Moving) { Moving = false; OutputOk = OnSpeaker = true; PeakOut = 0; } }
void vTaskDelete(TaskHandle_t t) {}
void xTaskNotifyGive(TaskHandle_t t) {}
BaseType_t xTaskCreatePinnedToCore(void (*p)(void *), const char *n, unsigned s, void *a, unsigned o, TaskHandle_t *h, int c) { Task = p; TaskArg = a; *h = (TaskHandle_t)1; return pdPASS; }
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t t) { return 0; }
SemaphoreHandle_t xSemaphoreCreateMutex(void) { static StaticSemaphore_t s; return &s; }
int xSemaphoreTake(SemaphoreHandle_t s, TickType_t t) { CHECK(!s->held); s->held = 1; return 1; }
int xSemaphoreGive(SemaphoreHandle_t s) { CHECK(s->held); s->held = 0; return 1; }
uint32_t esp_random(void) { static uint32_t s = 7; return s = s * 1664525u + 1013904223u; }
size_t heap_caps_get_free_size(uint32_t c) { return 100000; }
size_t heap_caps_get_largest_free_block(uint32_t c) { return 50000; }
void *heap_caps_malloc(size_t n, uint32_t c) { return malloc(n); }
int esp_console_cmd_register(const esp_console_cmd_t *p) { return 0; }
esp_err_t nvs_open(const char *a, int b, nvs_handle_t *c) { return ESP_FAIL; }
void nvs_close(nvs_handle_t h) {}
esp_err_t nvs_commit(nvs_handle_t h) { return ESP_OK; }
esp_err_t nvs_get_u8(nvs_handle_t h, const char *k, uint8_t *p) { return ESP_FAIL; }
esp_err_t nvs_set_u8(nvs_handle_t h, const char *k, uint8_t v) { return ESP_OK; }
esp_err_t SDCard_Mount(sdmmc_card_t **p) { return ESP_OK; }
esp_err_t SDCard_Unmount(sdmmc_card_t *p) { return ESP_OK; }
AudioSink_t AudioOut_GetSink(void) { return kAudioSink_Fpga; }
bool AudioOut_HeadphoneJack(void) { return false; }
void AudioOut_SetSpeakerAlarm(bool On) { CHECK(!On); }
bool AudioOut_IsOnSpeaker(void) { return OnSpeaker; }
uint32_t AudioOut_GetRate(void) { return 43690; }
esp_err_t AudioOut_EnsureBuffer(void) { return ESP_OK; }
bool AudioOut_IsReady(void) { return true; }
void AudioOut_Flush(void) {}
void AudioOut_SetActive(bool a) {}
uint32_t AudioOut_GetUnderruns(void) { return 0; }
bool AudioOut_IsVerbose(void) { return false; }
size_t AudioOut_Write(const int16_t *p, size_t Bytes, uint32_t t)
{
    if (FirstFrame < 0) FirstFrame = Decoded;
    LastFrame = Decoded;
    for (size_t k = 0; k < Bytes / 2; ++k) { if (abs(p[k]) > PeakOut) PeakOut = abs(p[k]); if (Blocks == 0 && abs(p[k]) > FirstPeak) FirstPeak = abs(p[k]); }
    ++Blocks; ++Tick;
    if (Story != NULL) Story();
    return Bytes;
}
static bool Ready(void) { return OutputOk; }

static void Run(void (*pStory)(void))
{
    Story = pStory; Blocks = PeakOut = FirstPeak = 0; FirstFrame = -1;
    CHECK(Task != NULL);
    void (*p)(void *) = Task; Task = NULL;
    p(TaskArg);
    CHECK(Status.State == kMusic_Stopped && PlayerTask == NULL);
}

// Song Number: Frames long, loud except from Quiet to Quiet2 (frames).
static void MakeSong(unsigned Number, int Frames, int Quiet, int Quiet2)
{
    char Path[32]; snprintf(Path, sizeof(Path), "clip%u.mp3", Number);
    FILE *f = fopen(Path, "wb"); CHECK(f != NULL);
    uint8_t b[kFrame];
    for (int k = 0; k < Frames; ++k)
    {
        memset(b, 1, sizeof(b));
        b[0] = 0xAA; b[1] = k >= Quiet && k < Quiet2 ? 0 : 80; b[2] = (uint8_t)(k / 128); b[3] = (uint8_t)(k % 128);
        fwrite(b, 1, sizeof(b), f);
    }
    fclose(f);
}

static uint32_t Id, Id2;
static int Wraps, Prev;
static MusicStatus_t Seen;
static void Listen(void)                // for a while, with buttons that do nothing
{
    if (Blocks == 1) Prev = LastFrame;
    if (LastFrame < Prev) { ++Wraps; CHECK(LastFrame == 0); } else CHECK(LastFrame <= Prev + 1);
    Prev = LastFrame;
    if (Blocks == 100) { MusicPlayer_GetStatus(&Seen); MusicPlayer_Next(); MusicPlayer_Previous(); MusicPlayer_Seek(30); }
    if (Blocks == 200) CHECK(PendingCmd == 0);
    if (Blocks == 30000) MusicPlayer_Stop();
}
static void StopSoon(void) { if (Blocks == 100) { MusicPlayer_GetStatus(&Seen); MusicPlayer_Stop(); } }
static void Another(void)
{
    if (Blocks == 100) { CHECK(MusicPlayer_PlayClip(&(LibraryQueue_t){1, 2, 1}, 500, &Id2) == ESP_OK); FirstFrame = -1; }
    if (Blocks == 400) { MusicPlayer_GetStatus(&Seen); MusicPlayer_Stop(); }
}
static int Songs3, PrevSong;
static void WholeSongs(void)
{
    MusicStatus_t S; MusicPlayer_GetStatus(&S);
    if (S.Track != PrevSong) { ++Songs3; PrevSong = S.Track; char t[32]; snprintf(t, sizeof(t), "clip%d", S.Track - 1); CHECK(strcmp(S.Title, t) == 0); }
}
// The timer's beeps
static int Before;
static void AlarmByItself(void)
{
    MusicPlayer_GetStatus(&Seen);
    if (Blocks == 1) CHECK(Seen.State == kMusic_Playing && strcmp(Seen.Title, "Timer") == 0);
    if (Blocks % 700 == 0) CHECK(MusicPlayer_KeepAlarm());
    if (Blocks == 2000) MusicPlayer_SetAlarm(false);            // 3 seconds
    CHECK(Blocks <= 2000);
}
// Headphones gone while it beeps in them: it goes on, on the speaker.
static void AlarmMoves(void)
{
    CHECK(MusicPlayer_IsAlarmAlone());
    if (Blocks == 1000) { CHECK(PeakOut > 8000); OutputOk = false; Moving = true; }
    if (Blocks == 3000) { CHECK(!Moving && PeakOut == 0 && MusicPlayer_IsAlarmOn()); MusicPlayer_SetAlarm(false); }
    CHECK(Blocks <= 3000);
}
static void AlarmStopped(void) { if (Blocks == 100) MusicPlayer_Pause(); CHECK(Blocks <= 100); }
static void AlarmThenSongs(void)
{
    if (Blocks == 100 && Before == 0) { Before = 1; CHECK(MusicPlayer_PlayLibrary(&(LibraryQueue_t){1, 0, 3}, 0, "All songs", false) == ESP_OK); }
    if (Blocks == 200) MusicPlayer_SetAlarm(false);
    if (Blocks > 110) WholeSongs();
}
static int PausedAt, Stage, Quiet;
// The alarm goes off during a song: it pauses, only beeps, and stays paused until it's resumed.
static void AlarmInSong(void)
{
    const bool IsPaused = Status.State == kMusic_Paused;
    if (Stage == 0 && Blocks == 100) { Stage = 1; PausedAt = Decoded; MusicPlayer_SetAlarm(true); return; }
    if (Stage == 1 && IsPaused) { Stage = 2; PeakOut = 0; return; }
    if (Stage == 2 && Blocks % 300 == 0) CHECK(MusicPlayer_KeepAlarm());
    if (Stage == 2 && Blocks == 1500)
    {
        CHECK(IsPaused && Decoded <= PausedAt + 1 && (OnSpeaker ? PeakOut == 0 : PeakOut > 8000 && PeakOut < 9100));
        PausedAt = Decoded; Quiet = 0; Stage = 3; MusicPlayer_SetAlarm(false); return;
    }
    if (Stage == 3) { CHECK(IsPaused && Blocks == 1500); if (++Quiet == 20) { Stage = 4; MusicPlayer_Resume(); } return; }
    if (Stage == 4 && !IsPaused) { CHECK(Decoded <= PausedAt + 1); Stage = 5; }
    if (Stage == 5 && Blocks == 1700) { CHECK(PeakOut > 8000 && Decoded > PausedAt); MusicPlayer_Stop(); }
}
static void AlarmInPause(void)
{
    if (Blocks == 50 && Before == 0) { Before = 1; MusicPlayer_Pause(); return; }
    if (Status.State == kMusic_Paused && Before == 1) { Before = 2; PausedAt = Decoded; MusicPlayer_SetAlarm(true); PeakOut = 0; return; }
    if (Before == 2 && Blocks == 1000) { Before = 3; CHECK(PeakOut > 8000 && PeakOut < 9100 && Decoded == PausedAt && Status.State == kMusic_Paused); MusicPlayer_SetAlarm(false); return; }
    if (Before == 3 && Status.State == kMusic_Paused) { CHECK(Blocks == 1000); Before = 4; MusicPlayer_Resume(); return; }
    if (Before == 4 && Status.State == kMusic_Playing) { CHECK(Decoded <= PausedAt + 1); Before = 5; }
    if (Before == 5 && Blocks == 1200) MusicPlayer_Stop();
}
static int Paused;
static void PauseIt(void)
{
    if (Blocks == 50 && Status.State == kMusic_Playing) MusicPlayer_Pause();
    if (Status.State == kMusic_Paused && ++Paused == 3) MusicPlayer_Resume();
    if (Blocks == 300) MusicPlayer_Stop();
}
static void Unplug(void)
{
    if (Blocks == 50) OutputOk = false;
    if (Status.State == kMusic_Paused) { MusicPlayer_GetStatus(&Seen); CHECK(!Seen.Waiting); MusicPlayer_Stop(); }
}
static void Never(void) { if (Status.State == kMusic_Paused) { MusicPlayer_GetStatus(&Seen); CHECK(Seen.Waiting); } }

// Repeat: which songs play, in order (by the made-up song's number).
static int Order[64], OrderCount, OrderStop, NextAt, PrevAt;
static void Follow(void)
{
    static int Before;
    const bool Start = Blocks == 1 || Decoded < Before;
    Before = Decoded;
    if (!Start) return;
    MusicStatus_t S; MusicPlayer_GetStatus(&S);
    CHECK(strncmp(S.Title, "clip", 4) == 0);
    Order[OrderCount++] = S.Title[4] - '0';
    if (OrderCount == NextAt) { MusicPlayer_Next(); Before = 9999; }
    if (OrderCount == PrevAt) { MusicPlayer_Previous(); Before = 9999; }
    if (OrderCount >= OrderStop) MusicPlayer_Stop();
}
static void PlayOrder(size_t Start, bool Shuffle, int Stop)
{
    OrderCount = 0; OrderStop = Stop;
    CHECK(MusicPlayer_PlayLibrary(&(LibraryQueue_t){1, 7, 3}, Start, "Three", Shuffle) == ESP_OK);
    Run(Follow);
    for (int k = 0; k < OrderCount; ++k) printf("%d", Order[k]);
    puts("");
}

int main(void)
{
    CHECK(MusicPlayer_Init(Ready) == ESP_OK);
    MakeSong(0, 4000, 0, 0); MakeSong(1, 4000, 1500, 2600); MakeSong(2, 1000, 0, 0); MakeSong(3, 4000, 0, 4000);
    FILE *f = fopen("clip4.mp3", "wb"); for (int k = 0; k < 5000; ++k) fputc('x', f); fclose(f);
    MakeSong(5, 6, 0, 0); MakeSong(6, 40, 0, 0);
#define CLIP(n, At) CHECK(MusicPlayer_PlayClip(&(LibraryQueue_t){1, n, 1}, At, &Id) == ESP_OK)
    // From the middle, over the end and around, until it's stopped.
    CLIP(2, 500); CHECK(SlotUsed == 1); Run(Listen);
    CHECK(FirstFrame >= 500 && FirstFrame < 515 && Wraps >= 1 && FirstPeak < 2000 && PeakOut > 2000);
    CHECK(Seen.State == kMusic_Playing && Seen.HeardClip == Id && Seen.EndedClip != Id && !Seen.Waiting);
    CHECK(Seen.Title[0] == 0 && Seen.Artist[0] == 0 && Seen.Source[0] == 0);
    CHECK(Status.EndedClip == Id && !Status.BadClip && Stored == 0);
    // Not from a quiet place; a song that's all quiet plays anyway.
    CLIP(1, 400); Run(StopSoon);
    printf("quiet from 1500 to 2600: starts at %d\n", FirstFrame);
    CHECK(FirstFrame >= 2600 && FirstFrame < 3300);
    CLIP(3, 700); Run(StopSoon); CHECK(Seen.HeardClip == Id && PeakOut == 0);
    // Very short songs
    CLIP(6, 749); Run(StopSoon); CHECK(Seen.HeardClip == Id);
    CLIP(5, 749); Run(StopSoon); CHECK(Seen.HeardClip == Id);
    // The next clip while one plays
    CLIP(0, 300); Run(Another);
    CHECK(Id2 != Id && Seen.HeardClip == Id2 && FirstFrame >= 500 && FirstFrame < 520 && Status.EndedClip == Id2);
    // Files that don't play
    CLIP(4, 500); Run(StopSoon); CHECK(Status.EndedClip == Id && Status.BadClip && Status.HeardClip != Id);
    CLIP(77, 500); Run(StopSoon); CHECK(Status.EndedClip == Id && Status.BadClip);
    // Paused and resumed; headphones gone
    CLIP(0, 500); CHECK(!Status.BadClip); Run(PauseIt); CHECK(Paused == 3 && Blocks >= 300);
    CLIP(0, 500); Run(Unplug); CHECK(strcmp(Seen.Message, "Headphones disconnected") == 0 && Status.EndedClip == Id);
    CLIP(0, 500); Run(Never); CHECK(Status.EndedClip == Id && !Status.BadClip && strcmp(Status.Message, "Headphones didn't connect") == 0);
    OutputOk = true;
    // Whole songs, from the start to the end, with their names.
    CHECK(MusicPlayer_PlayLibrary(&(LibraryQueue_t){1, 0, 3}, 0, "All songs", false) == ESP_OK);
    Run(WholeSongs);
    CHECK(Songs3 == 3 && FirstFrame == 0 && LastFrame == 999 && Status.EndedClip == 0);
    // Repeat
    MakeSong(7, 60, 0, 0); MakeSong(8, 60, 0, 0); MakeSong(9, 60, 0, 0);
    PlayOrder(1, false, 20); CHECK(OrderCount == 2 && Order[0] == 8 && Order[1] == 9);
    MusicPlayer_SetRepeat(kRepeat_All);
    PlayOrder(1, false, 7);
    static const int kAll[] = {8, 9, 7, 8, 9, 7, 8};
    CHECK(OrderCount == 7 && memcmp(Order, kAll, sizeof(kAll)) == 0);
    PrevAt = 1; PlayOrder(0, false, 3); PrevAt = 0; CHECK(Order[1] == 9 && Order[2] == 7);
    PlayOrder(MUSIC_START_ANY, true, 60);               // every round has all three, none twice in a row
    CHECK(OrderCount == 60);
    int Different = 0;
    for (int k = 0; k < 60; k += 3)
    {
        CHECK(Order[k] + Order[k + 1] + Order[k + 2] == 24 && Order[k] != Order[k + 1] && Order[k + 1] != Order[k + 2]);
        if (k > 0) { CHECK(Order[k] != Order[k - 1]); Different += memcmp(Order + k, Order, 12) != 0; }
    }
    CHECK(Different > 5);
    MusicPlayer_SetRepeat(kRepeat_One);
    NextAt = 3; PlayOrder(1, false, 8); NextAt = 0;
    static const int kOne[] = {8, 8, 8, 9, 9, 9, 9, 9};
    CHECK(memcmp(Order, kOne, sizeof(kOne)) == 0);
    MusicPlayer_SetRepeat(kRepeat_Off);
    // The timer: alone, stopped from the headphones, with a song picked meanwhile, over a song, in a pause
    CHECK(!MusicPlayer_KeepAlarm());
    MusicPlayer_SetAlarm(true); CHECK(TaskArg != NULL); Run(AlarmByItself);
    CHECK(PeakOut > 8000 && PeakOut < 9100 && Blocks == 2000 && !MusicPlayer_KeepAlarm() && Task == NULL);
    MusicPlayer_SetAlarm(true); Run(AlarmStopped); CHECK(Blocks == 100 && !MusicPlayer_KeepAlarm() && Task == NULL);
    Songs3 = PrevSong = Before = 0; MusicPlayer_SetAlarm(true); Run(AlarmThenSongs); CHECK(Songs3 == 3 && !MusicPlayer_KeepAlarm());
    CHECK(MusicPlayer_PlayLibrary(&(LibraryQueue_t){1, 0, 3}, 0, "All songs", false) == ESP_OK && TaskArg == NULL);
    Stage = 0; Run(AlarmInSong); CHECK(Stage == 5);
    Before = 0; CHECK(MusicPlayer_PlayLibrary(&(LibraryQueue_t){1, 0, 3}, 0, "All songs", false) == ESP_OK);
    Run(AlarmInPause); CHECK(Before == 5);
    MusicPlayer_SetAlarm(true); Run(AlarmMoves); CHECK(Blocks == 3000 && !MusicPlayer_IsAlarmAlone()); OnSpeaker = false;
    // On the speaker the player only makes room: the beeps are added after the volume.
    OnSpeaker = true;
    MusicPlayer_SetAlarm(true); Run(AlarmByItself); CHECK(PeakOut == 0 && Blocks == 2000);
    CHECK(MusicPlayer_PlayLibrary(&(LibraryQueue_t){1, 0, 3}, 0, "All songs", false) == ESP_OK);
    Stage = 0; Run(AlarmInSong); CHECK(Stage == 5);
    OnSpeaker = false;
    // Only files that don't play: gives up, also with repeat.
    for (int m = 0; m < kNumRepeats; ++m)
    {
        MusicPlayer_SetRepeat((MusicRepeat_t)m);
        CHECK(MusicPlayer_PlayLibrary(&(LibraryQueue_t){1, 77, 3}, 0, "None", false) == ESP_OK);
        Run(NULL);
        CHECK(strcmp(Status.Message, "Could not play files") == 0);
        CLIP(4, 500); Run(NULL); CHECK(Status.EndedClip == Id && Status.BadClip);     // (a clip isn't repeated)
    }
    puts("PASS: clips from the middle, quiet places, short and broken files; whole songs as before");
    return 0;
}
