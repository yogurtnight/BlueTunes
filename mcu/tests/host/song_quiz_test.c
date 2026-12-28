// Song Quiz: rounds, points, picking songs, interruptions. The library, the
// player and the clock are stand-ins.
#include "../../main/song_quiz.c"
#include <stdlib.h>
#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static int64_t Now;
int64_t esp_timer_get_time(void) { return Now * 1000; }
static uint32_t Seed = 1;
uint32_t esp_random(void) { Seed = Seed * 1664525u + 1013904223u; return Seed >> 4; }

static uint16_t Saved = 0xFFFF;
esp_err_t nvs_open(const char *a, int b, nvs_handle_t *c) { return ESP_OK; }
void nvs_close(nvs_handle_t h) {}
esp_err_t nvs_commit(nvs_handle_t h) { return ESP_OK; }
esp_err_t nvs_get_u16(nvs_handle_t h, const char *k, uint16_t *p) { if (Saved == 0xFFFF) return ESP_FAIL; *p = Saved; return ESP_OK; }
esp_err_t nvs_set_u16(nvs_handle_t h, const char *k, uint16_t v) { Saved = v; return ESP_OK; }

static size_t Songs, Titles;            // song k has title k % Titles
static LibraryState_t LibState = kLibrary_Ready;
static bool ReaderOpen, Broken;
static unsigned Reads, MaxReads;
void Library_Open(LibraryView_t v) { CHECK(v == kLibView_Songs); }
void Library_Release(void) { ReaderOpen = false; if (Reads > MaxReads) MaxReads = Reads; Reads = 0; }
LibraryState_t Library_GetState(uint32_t *d, uint32_t *t, esp_err_t *e) { *d = 3; *t = 9; *e = ESP_OK; return LibState; }
size_t Library_NumSongs(void) { ReaderOpen = true; return Broken ? 0 : Songs; }
bool Library_SongAt(size_t k, LibrarySong_t *p)
{
    CHECK(k < Songs); ++Reads; ReaderOpen = true;
    p->Queue = (LibraryQueue_t){0, (uint32_t)k, 1};
    p->TitleId = (uint32_t)(k % Titles) + 1;
    snprintf(p->Title, sizeof(p->Title), "Title %u", (unsigned)(k % Titles));
    snprintf(p->Artist, sizeof(p->Artist), "Artist %u", (unsigned)(k % Titles));
    return true;
}

static MusicStatus_t S;
static uint32_t Clips;
static unsigned PlayingTitle, Prepares, Stops;
static esp_err_t PlayResult;
static bool PrepareFails;
void MusicPlayer_GetStatus(MusicStatus_t *p) { *p = S; }
void MusicPlayer_Stop(void) { if (S.State != kMusic_Stopped) S.EndedClip = Clips; S.State = kMusic_Stopped; S.Message[0] = 0; ++Stops; }
esp_err_t MusicPlayer_PlayClip(const LibraryQueue_t *q, unsigned At, uint32_t *pClip)
{
    CHECK(q->Count == 1 && At >= 100 && At < 750 && !ReaderOpen);
    if (PlayResult != ESP_OK) { snprintf(S.Message, sizeof(S.Message), "Not enough memory"); return PlayResult; }
    *pClip = ++Clips; S.State = kMusic_Playing; S.BadClip = false; S.Message[0] = 0;
    PlayingTitle = (unsigned)(q->Order % Titles);
    return ESP_OK;
}
static esp_err_t PrepareIt(void) { ++Prepares; if (PrepareFails) { snprintf(S.Message, sizeof(S.Message), "Pair headphones first"); return ESP_FAIL; } return ESP_OK; }

static const AudioUIQuiz_t *Step(int Ms) { Now += Ms; return SongQuiz_Update(); }
static int RightOne(const AudioUIQuiz_t *q)
{
    char t[32]; snprintf(t, sizeof(t), "Title %u", PlayingTitle);
    int Found = -1;
    for (int k = 0; k < kAudioUI_QuizChoices; ++k)
    {
        if (strcmp(q->Titles[k], t) == 0) { CHECK(Found < 0); Found = k; }
        for (int m = 0; m < k; ++m) CHECK(strcmp(q->Titles[k], q->Titles[m]) != 0);
    }
    CHECK(Found >= 0);
    return Found;
}
static const AudioUIQuiz_t *ToPlaying(void)
{
    for (int k = 0; k < 200; ++k)
    {
        const AudioUIQuiz_t *q = Step(30);
        if (q->State == kAudioUI_QuizStarting && k > 3) S.HeardClip = Clips;
        if (q->State == kAudioUI_QuizPlaying) return q;
        CHECK(q->State != kAudioUI_QuizOver && q->State != kAudioUI_QuizTooFew);
    }
    CHECK(!"started");
    return NULL;
}

// Delay: until the answer; Kind 0 right, 1 wrong, 2 none.
static const AudioUIQuiz_t *PlayRound(int Delay, int Kind)
{
    const AudioUIQuiz_t *q = ToPlaying();
    const int Right = RightOne(q);
    const uint16_t Score = q->Score;
    CHECK(q->Right == -1 && q->Artist[0] == 0);         // not given away
    q = Step(Delay);
    if (Kind != 2) SongQuiz_Answer(Kind == 0 ? Right : (Right + 1) % kAudioUI_QuizChoices);
    CHECK(q->State == kAudioUI_QuizAnswer && q->Right == Right && q->Artist[0] != 0);
    CHECK(q->Score == Score + q->Points && (Kind == 0) == (q->Points > 0));
    CHECK(q->Picked == (Kind == 2 ? -1 : Kind == 0 ? Right : (Right + 1) % kAudioUI_QuizChoices));
    SongQuiz_Answer(Right);                             // too late
    CHECK(q->Score == Score + q->Points);
    return q;
}

static void Game(size_t NumSongs, size_t NumTitles)
{
    Songs = NumSongs; Titles = NumTitles;
    SongQuiz_Start();
    unsigned Seen[10];
    for (int r = 0; r < 10; ++r)
    {
        const AudioUIQuiz_t *q = PlayRound(500, 0);
        CHECK(q->Round == r + 1 && q->Points == 100);
        Seen[r] = PlayingTitle;
        if (NumTitles >= 10) for (int k = 0; k < r; ++k) CHECK(Seen[k] != Seen[r]);
        if (r > 0) CHECK(Seen[r] != Seen[r - 1]);
        if (r % 2) SongQuiz_Next();                     // (too early)
        CHECK(Step(100)->State == kAudioUI_QuizAnswer);
        if (r % 2) { Step(400); SongQuiz_Next(); } else Step(3000);
        CHECK(q->State == (r == 9 ? kAudioUI_QuizOver : kAudioUI_QuizStarting));
    }
    CHECK(SongQuiz_Update()->Score == 1000 && Q.Correct == 10 && Q.Best == 1000 && Saved == 1000 && !ReaderOpen);
    CHECK(S.State == kMusic_Stopped);
}

int main(void)
{
    SongQuiz_Init(PrepareIt);
    // The index first, and the music that was playing has to end.
    Songs = 299; Titles = 280;
    S.State = kMusic_Paused;
    LibState = kLibrary_Reading;
    SongQuiz_Start();
    CHECK(Stops == 1);
    CHECK(Step(30)->State == kAudioUI_QuizLibrary && Q.Library == kAudioUI_BrowseReading && Q.Done == 3 && Q.Total == 9);
    LibState = kLibrary_Ready;
    S.State = kMusic_Playing;
    CHECK(Step(30)->State == kAudioUI_QuizLibrary);
    S.State = kMusic_Stopped;
    CHECK(Step(30)->State == kAudioUI_QuizStarting && Q.Round == 1 && Prepares == 1);

    // Points: all for a second, then fewer, never none for the right one.
    static const struct { int Delay, Kind, Points; } kRoundsTo[] = {
        {0, 0, 100}, {999, 0, 100}, {1900, 0, 91}, {5500, 0, 55}, {9990, 0, 10}, {300, 1, 0}, {10000, 2, 0}, {9000, 1, 0}, {2800, 0, 82}, {15000, 2, 0}};
    int Sum = 0;
    for (int r = 0; r < 10; ++r)
    {
        const AudioUIQuiz_t *q = PlayRound(kRoundsTo[r].Delay, kRoundsTo[r].Kind);
        CHECK(q->Points == kRoundsTo[r].Points && q->Round == r + 1);
        Sum += q->Points;
        Step(3000);
    }
    CHECK(Q.State == kAudioUI_QuizOver && Q.Score == Sum && Q.Correct == 6 && Q.Best == Sum && Q.NewBest && Saved == Sum);
    CHECK(Prepares == 1);

    // Interrupted: same round, another song; after an answer: the next round.
    SongQuiz_Start();
    CHECK(Q.Score == 0 && Q.Best == Sum && !Q.NewBest);
    ToPlaying();
    unsigned Title = PlayingTitle;
    S.State = kMusic_Paused; snprintf(S.Message, sizeof(S.Message), "Headphones disconnected");
    CHECK(Step(30)->State == kAudioUI_QuizPaused && strcmp(Q.Message, "Headphones disconnected") == 0 && S.State == kMusic_Stopped);
    Step(100000);
    CHECK(Q.State == kAudioUI_QuizPaused);
    SongQuiz_Next();
    ToPlaying();
    CHECK(Q.Round == 1 && PlayingTitle != Title && Q.Message[0] == 0 && Prepares == 3);
    SongQuiz_Pause(); SongQuiz_Next();
    CHECK(PlayRound(100, 0)->Round == 1);
    SongQuiz_Pause();
    CHECK(Q.State == kAudioUI_QuizPaused && Q.Score == 100);
    SongQuiz_Next();
    for (int r = 2; r <= 10; ++r) { CHECK(PlayRound(100, 1)->Round == r); if (r < 10) Step(3000); }
    SongQuiz_Pause();                                   // the last answer counts
    CHECK(Q.State == kAudioUI_QuizOver && Q.Score == 100 && !Q.NewBest && Saved == Sum);
    CHECK(SongQuiz_GetBest() == Sum);
    SongQuiz_EraseBest();
    CHECK(SongQuiz_GetBest() == 0 && Q.Best == 0 && Saved == 0);

    // Waiting for headphones isn't an interruption; giving up is.
    SongQuiz_Start(); Step(30);
    S.State = kMusic_Paused; S.Waiting = true; snprintf(S.Message, sizeof(S.Message), "Connecting headphones");
    CHECK(Step(20000)->State == kAudioUI_QuizStarting && strcmp(Q.Message, "Connecting headphones") == 0);
    S.State = kMusic_Stopped; S.Waiting = false; S.EndedClip = Clips; snprintf(S.Message, sizeof(S.Message), "Headphones didn't connect");
    CHECK(Step(30)->State == kAudioUI_QuizPaused && strcmp(Q.Message, "Headphones didn't connect") == 0);

    // Files that don't play: others instead, but not forever.
    SongQuiz_Start(); Step(30);
    for (int k = 0; k < 4; ++k)
    {
        S.EndedClip = Clips; S.BadClip = true;
        CHECK(Step(30)->State == kAudioUI_QuizStarting && Q.Round == 1);
    }
    CHECK(PlayRound(100, 0)->Round == 1);
    Step(3000);
    for (int k = 0; k < 5; ++k)
    {
        CHECK(Q.State == kAudioUI_QuizStarting);
        S.State = kMusic_Stopped; S.EndedClip = Clips; S.BadClip = true; Step(30);
    }
    CHECK(Q.State == kAudioUI_QuizPaused);
    PlayResult = ESP_ERR_NO_MEM; SongQuiz_Next(); Step(30);
    CHECK(Q.State == kAudioUI_QuizPaused && strcmp(Q.Message, "Not enough memory") == 0);
    PlayResult = ESP_OK; PrepareFails = true; SongQuiz_Next(); Step(30);
    CHECK(Q.State == kAudioUI_QuizPaused && strcmp(Q.Message, "Pair headphones first") == 0);
    PrepareFails = false;
    SongQuiz_Stop();
    CHECK(Step(30)->State == kAudioUI_QuizOff && !ReaderOpen);

    // Small and odd libraries, and a card that can't be read.
    Reads = MaxReads = 0;
    Game(299, 299); Game(65535, 60000);
    printf("songs looked at for a round, normal: at most %u\n", MaxReads);
    Game(5, 5); Game(6, 6); Game(10, 10); Game(11, 11); Game(1000, 12); Game(12, 9);
    printf("in odd libraries: at most %u\n", MaxReads);
    for (size_t k = 1; k < 5; ++k)
    {
        Songs = k; Titles = k; SongQuiz_Start();
        CHECK(Step(30)->State == kAudioUI_QuizTooFew);
        Songs = 500; SongQuiz_Start();
        CHECK(Step(30)->State == kAudioUI_QuizTooFew);
    }
    Broken = true; SongQuiz_Start();
    CHECK(Step(30)->State == kAudioUI_QuizLibrary && Q.Library == kAudioUI_BrowseFailed && Q.Error == ESP_FAIL);
    Broken = false;

    // The right title is in every place about equally often.
    int Places[kAudioUI_QuizChoices] = {0};
    Songs = Titles = 299;
    for (int g = 0; g < 200; ++g)
    {
        SongQuiz_Start();
        for (int r = 0; r < 10; ++r) { ++Places[RightOne(ToPlaying())]; Step(10000); Step(3000); }
        CHECK(Q.State == kAudioUI_QuizOver && Q.Score == 0 && Q.Correct == 0);
    }
    for (int k = 0; k < kAudioUI_QuizChoices; ++k) CHECK(Places[k] > 320 && Places[k] < 480);
    puts("PASS: song quiz: rounds, points, songs, interruptions");
    return 0;
}
