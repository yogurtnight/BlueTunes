#include "song_quiz.h"

#include "library.h"
#include "music_player.h"

#include "esp_random.h"
#include "esp_timer.h"
#include "nvs.h"

#include <stdio.h>
#include <string.h>

enum {
    kRounds = 10,
    kTime_ms = 10000,           // to pick a title
    kFullPoints_ms = 1000,      // all the points until here (Bluetooth is late, too)
    kMaxPoints = 100, kMinPoints = 10,
    kReveal_ms = 3000,          // the right title is shown, the song goes on
    kMinReveal_ms = 400,        // a second press right after the answer isn't "next"
    kStart_ms = 60000,          // a clip that doesn't start by then never will
    kTries = 40,                // songs looked at by chance,
    kSearch = 64,               // then this many spread over the list
    kMaxBad = 5,                // unplayable files in a row
    kClipFrom = 100, kClipTo = 750,     // per mille of the song
};

static const char *const kNvsNamespace = "cm_audio";
static const char *const kNvsKeyBest = "quiz_best";

static AudioUIQuiz_t Q;
static esp_err_t (*PrepareOutput)(void);
static bool RoundDone;                  // answered: the next song is the next round
static bool Prepare;                    // before the next clip
static uint32_t Clip;
static uint32_t Played[kRounds];        // title ids of the game's songs
static size_t NumPlayed;
static unsigned Bad;
static uint32_t Since;                  // the state's start; playing: the clip's
static char SongArtist[sizeof(Q.Artist)];
static int SongRight;

static uint32_t Now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static void Enter(AudioUIQuizState_t State)
{
    Q.State = State;
    Since = Now_ms();
    ++Q.Generation;
}

static void SetMessage(const char *pText)
{
    if (strcmp(Q.Message, pText) == 0) return;
    snprintf(Q.Message, sizeof(Q.Message), "%s", pText);
    ++Q.Generation;
}

void SongQuiz_Init(esp_err_t (*pPrepare)(void))
{
    PrepareOutput = pPrepare;
}

static uint16_t LoadBest(void)
{
    nvs_handle_t Handle;
    uint16_t Best = 0;
    if (nvs_open(kNvsNamespace, NVS_READONLY, &Handle) != ESP_OK) return 0;
    if (nvs_get_u16(Handle, kNvsKeyBest, &Best) != ESP_OK || Best > kRounds * kMaxPoints) Best = 0;
    nvs_close(Handle);
    return Best;
}

static void SaveBest(uint16_t Best)
{
    nvs_handle_t Handle;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &Handle) != ESP_OK) return;
    (void)nvs_set_u16(Handle, kNvsKeyBest, Best);
    (void)nvs_commit(Handle);
    nvs_close(Handle);
}

uint16_t SongQuiz_GetBest(void)
{
    return LoadBest();
}

void SongQuiz_EraseBest(void)
{
    SaveBest(0);
    Q.Best = 0;
    printf("QUIZ best score erased\n");
}

static void Finish(void)
{
    MusicPlayer_Stop();
    Library_Release();
    Q.NewBest = Q.Score > Q.Best;
    if (Q.NewBest)
    {
        Q.Best = Q.Score;
        SaveBest(Q.Best);
    }
    SetMessage("");
    printf("QUIZ over: %u points, %u right, best %u\n", Q.Score, Q.Correct, Q.Best);
    Enter(kAudioUI_QuizOver);
}

// Something came in between: the clip stops, and A goes on with another song.
static void Interrupt(const char *pMessage)
{
    char Text[sizeof(Q.Message)];
    snprintf(Text, sizeof(Text), "%s", pMessage);
    MusicPlayer_Stop();
    if (RoundDone && Q.Round >= kRounds) { Finish(); return; }
    SetMessage(Text);
    Prepare = true;
    Enter(kAudioUI_QuizPaused);
}

static bool Contains(const uint32_t *pIds, size_t Count, uint32_t Id)
{
    for (size_t k = 0; k < Count; ++k) if (pIds[k] == Id) return true;
    return false;
}

// A song whose title isn't one of pIds: by chance, then (a small library, or
// many songs with one name) through the list.
static bool FindSong(const uint32_t *pIds, size_t Count, LibrarySong_t *pSong)
{
    const size_t Songs = Library_NumSongs();
    if (Songs == 0) return false;
    const size_t Steps = Songs < kSearch ? Songs : kSearch, First = esp_random() % Songs;
    for (size_t k = 0; k < kTries + Steps; ++k)
    {
        const size_t Index = k < kTries ? esp_random() % Songs : (First + (k - kTries) * Songs / Steps) % Songs;
        if (Library_SongAt(Index, pSong) && pSong->TitleId != 0 && !Contains(pIds, Count, pSong->TitleId)) return true;
    }
    return false;
}

// The next song and the titles to choose from. false: too few titles.
static bool PickSongs(LibraryQueue_t *pQueue)
{
    static LibrarySong_t Song;
    uint32_t Ids[kAudioUI_QuizChoices];
    if (!FindSong(Played, NumPlayed, &Song))
    {
        // Every title was played: again, but not the last one.
        if (NumPlayed == 0) return false;
        const uint32_t Last = Played[NumPlayed - 1];
        NumPlayed = 0;
        if (!FindSong(&Last, 1, &Song)) return false;
    }
    *pQueue = Song.Queue;
    if (NumPlayed == kRounds) memmove(Played, Played + 1, --NumPlayed * sizeof(Played[0]));
    Played[NumPlayed++] = Ids[0] = Song.TitleId;
    SongRight = (int)(esp_random() % kAudioUI_QuizChoices);
    snprintf(SongArtist, sizeof(SongArtist), "%s", Song.Artist);
    snprintf(Q.Titles[SongRight], sizeof(Q.Titles[0]), "%s", Song.Title);
    for (int k = 1; k < kAudioUI_QuizChoices; ++k)
    {
        if (!FindSong(Ids, (size_t)k, &Song)) return false;
        Ids[k] = Song.TitleId;
        snprintf(Q.Titles[(SongRight + k) % kAudioUI_QuizChoices], sizeof(Q.Titles[0]), "%s", Song.Title);
    }
    return true;
}

static void NextSong(void)
{
    if (RoundDone && Q.Round >= kRounds) { Finish(); return; }
    LibraryQueue_t Queue;
    if (Library_NumSongs() == 0)
    {
        Library_Release();
        MusicPlayer_Stop();
        Q.Library = kAudioUI_BrowseFailed;
        Q.Error = ESP_FAIL;
        Enter(kAudioUI_QuizLibrary);
        return;
    }
    const bool Enough = PickSongs(&Queue);
    Library_Release();          // (the RAM is for the music now)
    if (!Enough)
    {
        MusicPlayer_Stop();
        Enter(kAudioUI_QuizTooFew);
        return;
    }
    if (RoundDone) { ++Q.Round; RoundDone = false; }
    Q.Right = Q.Picked = -1;
    Q.Points = 0;
    Q.Artist[0] = '\0';
    Q.TimeLeft = 1000;
    SetMessage("");
    esp_err_t Result = Prepare && PrepareOutput != NULL ? PrepareOutput() : ESP_OK;
    Prepare = false;
    if (Result == ESP_OK)
        Result = MusicPlayer_PlayClip(&Queue, kClipFrom + esp_random() % (kClipTo - kClipFrom), &Clip);
    if (Result != ESP_OK)
    {
        static MusicStatus_t S;     // (big for the menu's stack)
        MusicPlayer_GetStatus(&S);
        Interrupt(S.Message);
        return;
    }
    Enter(kAudioUI_QuizStarting);
}

void SongQuiz_Start(void)
{
    MusicPlayer_Stop();
    const uint32_t Generation = Q.Generation;
    memset(&Q, 0, sizeof(Q));
    Q.Generation = Generation;
    Q.Rounds = kRounds;
    Q.Best = LoadBest();
    Q.Right = Q.Picked = -1;
    NumPlayed = 0;
    Bad = 0;
    RoundDone = true;
    Prepare = true;
    Library_Open(kLibView_Songs);       // looks for new songs, if it's time to
    Enter(kAudioUI_QuizLibrary);
}

static void ShowAnswer(int Choice, uint32_t Taken)
{
    Q.Picked = (int8_t)Choice;
    Q.Right = (int8_t)SongRight;
    snprintf(Q.Artist, sizeof(Q.Artist), "%s", SongArtist);
    if (Choice == SongRight)
    {
        const uint32_t Left = Taken <= kFullPoints_ms ? kTime_ms - kFullPoints_ms : kTime_ms - Taken;
        Q.Points = (uint8_t)(kMinPoints + (kMaxPoints - kMinPoints) * Left / (kTime_ms - kFullPoints_ms));
        Q.Score = (uint16_t)(Q.Score + Q.Points);
        ++Q.Correct;
    }
    RoundDone = true;
    Bad = 0;
    printf("QUIZ %u/%u: %s after %u ms, +%u\n", Q.Round, Q.Rounds, Choice < 0 ? "time's up" :
           Choice == SongRight ? "right" : "wrong", (unsigned)Taken, Q.Points);
    Enter(kAudioUI_QuizAnswer);
}

const AudioUIQuiz_t *SongQuiz_Update(void)
{
    if (Q.State == kAudioUI_QuizOff || Q.State == kAudioUI_QuizPaused || Q.State == kAudioUI_QuizOver ||
        Q.State == kAudioUI_QuizTooFew) return &Q;
    static MusicStatus_t S;     // (big for the menu's stack)
    MusicPlayer_GetStatus(&S);
    const uint32_t In = Now_ms() - Since;
    if (Q.State == kAudioUI_QuizLibrary)
    {
        if (Q.Library == kAudioUI_BrowseFailed) return &Q;
        uint32_t Done, Total;
        esp_err_t Error;
        const AudioUIBrowseState_t State = (AudioUIBrowseState_t)Library_GetState(&Done, &Total, &Error);
        if (State != Q.Library || Done != Q.Done || Total != Q.Total)
        {
            Q.Library = State;
            Q.Done = Done;
            Q.Total = Total;
            Q.Error = Error;
            ++Q.Generation;
        }
        // (The music that was playing, or the last clip, has to be over.)
        if (State == kAudioUI_BrowseReady && S.State == kMusic_Stopped) NextSong();
        return &Q;
    }
    const bool Ended = S.EndedClip == Clip;
    const bool Paused = S.State == kMusic_Paused && !S.Waiting;
    if (Q.State == kAudioUI_QuizStarting)
    {
        if (Ended && S.BadClip && ++Bad < kMaxBad)
            NextSong();         // another one instead
        else if (Ended || Paused || In > kStart_ms) Interrupt(S.Message);
        else if (S.HeardClip == Clip)
        {
            SetMessage("");
            Enter(kAudioUI_QuizPlaying);
        }
        else SetMessage(S.State == kMusic_Paused ? S.Message : "");
    }
    else if (Q.State == kAudioUI_QuizPlaying)
    {
        Q.TimeLeft = (uint16_t)(In >= kTime_ms ? 0 : 1000 - In * 1000 / kTime_ms);
        if (Ended || Paused) Interrupt(S.Message);
        else if (In >= kTime_ms) ShowAnswer(-1, In);
    }
    else if (Ended || Paused) Interrupt(S.Message);     // (after an answer: that one counts)
    else if (In >= kReveal_ms) NextSong();
    return &Q;
}

void SongQuiz_Answer(int Choice)
{
    if (Q.State != kAudioUI_QuizPlaying || Choice < 0 || Choice >= kAudioUI_QuizChoices) return;
    const uint32_t Taken = Now_ms() - Since;
    if (Taken < kTime_ms) ShowAnswer(Choice, Taken);
}

void SongQuiz_Next(void)
{
    if (Q.State == kAudioUI_QuizAnswer && Now_ms() - Since >= kMinReveal_ms) NextSong();
    else if (Q.State == kAudioUI_QuizPaused)
    {
        SetMessage("");
        Bad = 0;
        Library_Open(kLibView_Songs);
        Q.Library = kAudioUI_BrowseChecking;
        Enter(kAudioUI_QuizLibrary);
    }
}

void SongQuiz_Pause(void)
{
    if (Q.State == kAudioUI_QuizStarting || Q.State == kAudioUI_QuizPlaying || Q.State == kAudioUI_QuizAnswer ||
        (Q.State == kAudioUI_QuizLibrary && Q.Library <= kAudioUI_BrowseReady))
        Interrupt("");
}

void SongQuiz_Stop(void)
{
    if (Q.State == kAudioUI_QuizOff) return;
    MusicPlayer_Stop();
    Library_Release();
    Enter(kAudioUI_QuizOff);
}
