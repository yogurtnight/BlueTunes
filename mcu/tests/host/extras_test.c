// SYSTEM: Extras: its lists, Song Quiz, Ping-Pong and the calculator's screen.
// Renders to PPM when CHROMATIC_TEST_RENDER_DIR is set.
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "about.h"
#include "audio_ui.h"
#include "countdown.h"
#include "extras.h"
#include "lang.h"
#include "menu_mgr.h"
#include "nvs.h"
#include "tab_shared.h"
#include "../../components/osd/system/ping_pong.c"      // (to see its state)

static bool Visible = true, IsFast;
static uint16_t Held;
static lv_obj_t *Screen;
static Tab_DrawCtx_t DrawCtx;
bool OSD_IsVisible(void) { return Visible; }
void OSD_SetFast(bool On) { IsFast = On; }
uint16_t Button_GetHeld(void) { return Held; }

// The rest of the SYSTEM tab
static bool SystemShown;
OSD_Result_t About_DrawTab(void *pArg) { (void)pArg; SystemShown = true; return kOSD_Result_Ok; }
OSD_Result_t About_OnTabButton(const Button_t Button, const ButtonState_t State, void *pArg) { (void)Button; (void)State; (void)pArg; return kOSD_Result_Ok; }
OSD_Result_t About_OnTabTransition(void *pArg) { (void)pArg; return kOSD_Result_Ok; }
uint16_t About_ClaimedButtons(void) { return 0; }

static AudioUIQuiz_t Quiz;
static int QuizStarts, QuizStops, QuizNexts, QuizPauses, QuizAnswered;
static void SetQuiz(AudioUIQuizState_t State) { Quiz.State = State; ++Quiz.Generation; }
static void QuizStart(void) { ++QuizStarts; memset(&Quiz, 0, offsetof(AudioUIQuiz_t, Generation)); Quiz.Rounds = 10; Quiz.Right = Quiz.Picked = -1; SetQuiz(kAudioUI_QuizLibrary); }
static const AudioUIQuiz_t *QuizUpdate(void) { return &Quiz; }
static void QuizAnswer(int Choice) { QuizAnswered = Choice; }
static void QuizNext(void) { ++QuizNexts; }
static void QuizPause(void) { ++QuizPauses; }
static void QuizStop(void) { ++QuizStops; Quiz.State = kAudioUI_QuizOff; }

// The saved high score of Bricks
static uint16_t SavedScore;
esp_err_t nvs_open(const char *a, int b, nvs_handle_t *c) { (void)a; (void)b; *c = 1; return ESP_OK; }
void nvs_close(nvs_handle_t h) { (void)h; }
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }
esp_err_t nvs_get_u16(nvs_handle_t h, const char *k, uint16_t *p) { (void)h; assert(strcmp(k, "bricks") == 0); *p = SavedScore; return ESP_OK; }
esp_err_t nvs_set_u16(nvs_handle_t h, const char *k, uint16_t v) { (void)h; assert(strcmp(k, "bricks") == 0); SavedScore = v; return ESP_OK; }

static bool ScreenOff;
void Brightness_SetScreenOff(bool Off) { ScreenOff = Off; }
bool Brightness_IsScreenOff(void) { return ScreenOff; }

// The alarm
static bool Alarm;
static int AlarmStarts, Keeps;
static void SetAlarm(bool On) { if (On) ++AlarmStarts; Alarm = On; }
static bool KeepAlarm(void) { ++Keeps; return Alarm; }

static uint16_t Best = 680;
static int Erases;
static uint16_t QuizBest(void) { return Best; }
static void QuizEraseBest(void) { ++Erases; Best = 0; }
static bool HaveQuiz = true;
const AudioUIBackend_t *AudioUI_GetBackend(void)
{
    static const AudioUIBackend_t kBackend = { .QuizStart = QuizStart, .QuizUpdate = QuizUpdate, .QuizAnswer = QuizAnswer,
                                               .QuizNext = QuizNext, .QuizPause = QuizPause, .QuizStop = QuizStop,
                                               .QuizBest = QuizBest, .QuizEraseBest = QuizEraseBest,
                                               .SetAlarm = SetAlarm, .KeepAlarm = KeepAlarm };
    return HaveQuiz ? &kBackend : NULL;
}

static void Pass(void) { SystemShown = false; assert(Extras_DrawTab(&DrawCtx) == kOSD_Result_Ok); Countdown_Poll(lv_layer_top()); }

static lv_color_t Frame[160 * 144], Buffer[160 * 144];
static void Flush(lv_disp_drv_t *pDrv, const lv_area_t *pArea, lv_color_t *pPixels)
{
    for (int y = pArea->y1; y <= pArea->y2; ++y)
        for (int x = pArea->x1; x <= pArea->x2; ++x)
            Frame[y * 160 + x] = *pPixels++;
    lv_disp_flush_ready(pDrv);
}

static void Snapshot(const char *Name)
{
    lv_refr_now(NULL);
    const char *Dir = getenv("CHROMATIC_TEST_RENDER_DIR");
    if (Dir == NULL) return;
    char Path[512];
    snprintf(Path, sizeof(Path), "%s/%s.ppm", Dir, Name);
    FILE *pFile = fopen(Path, "wb");
    assert(pFile);
    fprintf(pFile, "P6\n160 144\n255\n");
    for (int i = 0; i < 160 * 144; ++i)
    {
        const uint32_t c = lv_color_to32(Frame[i]);
        const unsigned char Rgb[3] = {(c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF};
        fwrite(Rgb, 1, 3, pFile);
    }
    fclose(pFile);
}

static lv_obj_t *Text(lv_obj_t *pObj, const char *Value)
{
    lv_obj_update_layout(pObj);     // LONG_DOT labels shorten their text until laid out
    if (lv_obj_check_type(pObj, &lv_label_class) && !lv_obj_has_flag(pObj, LV_OBJ_FLAG_HIDDEN) &&
        strcmp(lv_label_get_text(pObj), Value) == 0) return pObj;
    for (uint32_t i = 0; i < lv_obj_get_child_cnt(pObj); ++i)
    {
        lv_obj_t *pFound = Text(lv_obj_get_child(pObj, i), Value);
        if (pFound != NULL) return pFound;
    }
    return NULL;
}

static void Press(Button_t Button, int Times) { while (Times-- > 0) Extras_OnTabButton(Button, kButtonState_Pressed, NULL); Pass(); }
static void Click(Button_t Button) { Press(Button, 1); }

// The tab changed
void MenuMgr_Refresh(void) { Extras_OnTabTransition(NULL); }

static void OpenExtras(void)
{
    MenuMgr_Refresh();
    Pass();
    assert(SystemShown && !IsFast && lv_obj_get_child_cnt(Screen) == 0);
    Extras_OnButton(kButton_A, kButtonState_Pressed, NULL);
    Pass();
    assert(!SystemShown && Extras_ClaimedButtons() == 0);
}

static void CheckPicture(void)      // what was drawn piece by piece is what a full redraw gives
{
    static lv_color_t Pieces[160 * 144];
    lv_refr_now(NULL);
    memcpy(Pieces, Frame, sizeof(Pieces));
    lv_obj_invalidate(Screen);
    lv_refr_now(NULL);
    assert(memcmp(Pieces, Frame, sizeof(Pieces)) == 0);
}

// Who: 0 nobody plays, 1 follows the ball. Returns whether the player won.
static bool PlayMatch(int Who, unsigned Frame_ms, long *pTime)
{
    long Time = 0, Frames = 0;
    Press(kButton_A, 1);
    assert(G.State == kState_Serve && IsFast && G.Score[0] == 0 && G.Score[1] == 0);
    while (G.State != kState_Over)
    {
        const float Middle = G.PaddleY[0] + kPaddleH / 2.0f, Ball = G.BallY + kBall / 2.0f + (float)(G.Score[1] % 3 * 5 - 5);
        Held = Who == 0 ? 0 : Ball < Middle - 3 ? 1u << kButton_Up : Ball > Middle + 3 ? 1u << kButton_Down : 0;
        lv_tick_inc(Frame_ms);
        Time += Frame_ms;
        Pass();
        assert(G.PaddleY[0] >= kTop && G.PaddleY[0] <= kBottom - kPaddleH && G.PaddleY[1] >= kTop && G.PaddleY[1] <= kBottom - kPaddleH);
        assert(G.BallY >= kTop && G.BallY <= kBottom - kBall && G.BallX > -20 && G.BallX < kOSD_Width_px + 20);
        assert(G.SpeedX != 0 && G.SpeedX <= kTopSpeed && G.SpeedX >= -kTopSpeed);
        if (++Frames % 37 == 0) CheckPicture();
        assert(Time < 3000000);
    }
    Held = 0;
    assert(!IsFast && (G.Score[0] == kWin) != (G.Score[1] == kWin));
    *pTime += Time;
    return G.Score[0] == kWin;
}

static void TestPingPong(void)
{
    char Name[40];
    OSD_SetLanguage(kLang_English);
    OpenExtras();
    Press(kButton_A, 1);
    Press(kButton_Down, 1);
    Press(kButton_A, 1);
    assert(G.State == kState_Start && Extras_ClaimedButtons() == ((1u << kButton_Left) | (1u << kButton_Right) | (1u << kButton_Start)));
    Press(kButton_Left, 1);
    for (int L = 0; L < kNumLevels; ++L)
    {
        assert((int)Level == L);
        int Won = 0; long Time = 0;
        for (int k = 0; k < 12; ++k) { Won += PlayMatch(1, k % 3 == 0 ? 16 : k % 3 == 1 ? 20 : 33, &Time); Press(kButton_B, 1); assert(G.State == kState_Start); }
        printf("%s: a careful player wins %d of 12, %ld s a game\n", kLevels[L].pName, Won, Time / 12000);
        Time = 0;
        for (int k = 0; k < 3; ++k) { assert(!PlayMatch(0, 20, &Time)); Press(kButton_B, 1); }
        printf("    nobody playing: %ld s\n", Time / 3000);
        Press(kButton_Right, 1);
    }
    // Pauses: B, START, and the menu closing
    Press(kButton_A, 1);
    for (int k = 0; k < 90; ++k) { lv_tick_inc(20); Pass(); }
    assert(G.State == kState_Playing && IsFast);
    Snapshot("p-playing");
    for (int Way = 0; Way < 3; ++Way)
    {
        if (Way < 2) Press(Way == 0 ? kButton_B : kButton_Start, 1);
        else { Visible = false; for (int k = 0; k < 20; ++k) { lv_tick_inc(20); Pass(); } Visible = true; }
        assert(G.State == kState_Paused && !IsFast && Text(Screen, "Paused"));
        const float X = G.BallX, Y = G.BallY;
        if (Way == 0) Snapshot("p-paused");
        for (int k = 0; k < 100; ++k) { lv_tick_inc(100); Pass(); }
        assert(G.BallX == X && G.BallY == Y);
        Press(kButton_A, 1);
        assert(G.State == kState_Playing && IsFast && !Text(Screen, "Paused"));
        CheckPicture();
    }
    Press(kButton_B, 2);
    assert(!IsFast && Text(Screen, "Song Quiz") && Extras_ClaimedButtons() == 0);
    // The tab changes in the middle of it
    Press(kButton_A, 1); Press(kButton_A, 1);
    assert(IsFast);
    MenuMgr_Refresh();
    Pass();
    assert(!IsFast && SystemShown && lv_obj_get_child_cnt(Screen) == 0);
    for (int L = 0; L < kNumLangs; ++L)
    {
        OSD_SetLanguage(L);
        OpenExtras();
        Press(kButton_A, 1); Press(kButton_Down, 1);
        snprintf(Name, sizeof(Name), "x-games-%02d", L); Snapshot(Name);
        Press(kButton_A, 1);
        snprintf(Name, sizeof(Name), "p-start-%02d", L); Snapshot(Name);
        long Time = 0;
        (void)PlayMatch(0, 20, &Time);
        snprintf(Name, sizeof(Name), "p-over-%02d", L); Snapshot(Name);
        Press(kButton_B, 2); assert(Extras_ClaimedButtons() == 0);
        Press(kButton_B, 1); Press(kButton_Down, 1);
        snprintf(Name, sizeof(Name), "x-extras-%02d", L); Snapshot(Name);
        Press(kButton_A, 1);
        assert(Text(Screen, Tr("Calculator")));
        Press(kButton_A, 1);
        assert(Extras_ClaimedButtons() & (1u << kButton_Start));
        Press(kButton_A, 1);                                    // the 5
        snprintf(Name, sizeof(Name), "c-%02d", L); Snapshot(Name);
        Press(kButton_Right, 2); Press(kButton_A, 1);           // -
        Press(kButton_Right, 2); Press(kButton_A, 1);           // 5
        Press(kButton_Start, 1);
        assert(Text(Screen, "5 - 5 ="));
        CheckPicture();
        Press(kButton_B, 1);                                    // cleared,
        assert(Text(Screen, Tr("B: Back")));
        Press(kButton_B, 1);                                    // left,
        assert(Text(Screen, Tr("Calculator")));
        Press(kButton_B, 2);                                    // and out
        assert(SystemShown);
    }
}

// Erased only by START, START.
static void TestHighScores(void)
{
    char Name[40];
    for (int L = 0; L < kNumLangs; ++L)
    {
        OSD_SetLanguage(L);
        OpenExtras();
        Press(kButton_A, 1); Press(kButton_Up, 1);
        assert(Text(Screen, Tr("High Scores")));
        snprintf(Name, sizeof(Name), "h-list-%02d", L); Snapshot(Name);
        Best = 680; Erases = 0; SavedScore = 4321;
        Press(kButton_A, 1);
        assert(Text(Screen, "680") && Text(Screen, "4321") && Text(Screen, Tr("START: Erase\nB: Back")));
        snprintf(Name, sizeof(Name), "h-score-%02d", L); Snapshot(Name);
        static const Button_t kOthers[] = {kButton_A, kButton_B, kButton_Up, kButton_Down, kButton_Left, kButton_Right};
        for (size_t k = 0; k < sizeof(kOthers) / sizeof(kOthers[0]); ++k)
        {
            Press(kButton_Start, 1);
            assert(Text(Screen, Tr("Erase all high scores?\nSTART again: Erase\nB: Keep them")));
            Press(kOthers[k], 1);                               // changed their mind
            assert(Erases == 0 && Text(Screen, "680") && Text(Screen, Tr("START: Erase\nB: Back")));
        }
        Press(kButton_Start, 2);                                // both before it was asked: no
        assert(Erases == 0);
        snprintf(Name, sizeof(Name), "h-ask-%02d", L); Snapshot(Name);
        Press(kButton_Start, 1);
        assert(Erases == 1 && Best == 0 && SavedScore == 0 && !Text(Screen, "680") && Text(Screen, Tr("B: Back")));
        snprintf(Name, sizeof(Name), "h-none-%02d", L); Snapshot(Name);
        Press(kButton_Start, 1); Press(kButton_Start, 1);
        assert(Erases == 1);                                    // nothing left to erase
        Press(kButton_B, 1);
        assert(Text(Screen, Tr("Song Quiz")) && Extras_ClaimedButtons() == 0);
        // Left while it asks: it doesn't ask any more
        Best = 5; Press(kButton_A, 1); Press(kButton_Start, 1);
        OpenExtras();
        Press(kButton_A, 1); Press(kButton_Up, 1); Press(kButton_A, 1); Press(kButton_Start, 1);
        assert(Erases == 1 && Best == 5);
    }
}

static void Wait(uint32_t Time_ms, uint32_t Step_ms)
{
    for (; Time_ms > 0; Time_ms -= Time_ms < Step_ms ? Time_ms : Step_ms) { lv_tick_inc(Time_ms < Step_ms ? Time_ms : Step_ms); Pass(); }
}

static void OpenApplication(int Row)
{
    OpenExtras();
    Press(kButton_Down, 1); Press(kButton_A, 1); Press(kButton_Down, Row); Press(kButton_A, 1);
}

static void TestStopwatch(void)
{
    OSD_SetLanguage(kLang_English);
    OpenApplication(1);
    assert(Text(Screen, "A: Start\nB: Back"));
    Press(kButton_Start, 1);                                    // nothing yet
    Press(kButton_A, 1);
    assert(Text(Screen, "A: Stop\nSTART: Lap"));
    Wait(12340, 33); Press(kButton_Start, 1);
    assert(Text(Screen, "1   0:12.34   0:12.34"));
    // Goes on in another tab, and with the menu closed
    Press(kButton_B, 1); MenuMgr_Refresh(); Visible = false; Wait(60000, 500); Visible = true;
    OpenApplication(1);
    Press(kButton_Start, 1);
    assert(Text(Screen, "2   1:00.00   1:12.34") && Text(Screen, "1   0:12.34   0:12.34"));
    Press(kButton_A, 1); Wait(5000, 100);                       // stopped
    assert(Text(Screen, "A: Start\nSTART: Reset"));
    Press(kButton_A, 1); Wait(660, 20); for (int k = 0; k < 3; ++k) { Press(kButton_Start, 1); Wait(1000, 20); }
    assert(Text(Screen, "3   0:00.66   1:13.00") && Text(Screen, "5   0:01.00   1:15.00") && !Text(Screen, "1   0:12.34   0:12.34"));
    Snapshot("s-laps");
    CheckPicture();
    Wait(3600000, 60000); Press(kButton_Start, 1);
    assert(Text(Screen, "6   01:00:01   01:01:16"));
    Snapshot("s-hour");
    CheckPicture();
    Wait(99u * 3600000, 600000); Press(kButton_A, 1); Press(kButton_A, 1);      // full: stays there
    assert(Text(Screen, "A: Start\nSTART: Reset"));
    Snapshot("s-full");
    Press(kButton_Start, 1);
    assert(Text(Screen, "A: Start\nB: Back") && !Text(Screen, "6   01:00:01   01:01:16"));
    Press(kButton_B, 1);
    assert(Text(Screen, "Stopwatch"));
}

// Seconds until it beeps, at most Most.
static int UntilAlarm(int Most)
{
    for (int k = 0; k < Most * 50; ++k) { if (Alarm) return k / 50; lv_tick_inc(20); Pass(); }
    return -1;
}

static void TestTimer(void)
{
    OpenApplication(2);
    assert(Text(Screen, "Timer") && Text(Screen, "Up/Down: Change\nA: Start\nB: Back"));
    Snapshot("t-set");
    // 5 minutes, unless changed
    Press(kButton_A, 1);
    assert(Text(Screen, "A: Pause\nB: Back\nSELECT: Screen off") && !Alarm);
    Press(kButton_Up, 3);                                       // not while it runs
    assert(UntilAlarm(400) == 300 && AlarmStarts == 1);
    assert(Text(lv_layer_top(), "Time's up") && Text(lv_layer_top(), "Press any button"));
    Snapshot("t-up");
    Wait(5000, 20); assert(Alarm && Keeps >= 4);
    assert(Countdown_TakesPress() && !Alarm && lv_obj_get_child_cnt(lv_layer_top()) == 0);
    assert(!Countdown_TakesPress());                            // only the one press
    Pass(); CheckPicture();
    // 5:00 -> 0:03, round the ends; down at 0 is 59
    Press(kButton_Up, 55); Press(kButton_Right, 1); Press(kButton_Up, 3); Press(kButton_Left, 2); Press(kButton_Down, 1); Press(kButton_Up, 1);
    Press(kButton_A, 1); Wait(1000, 20);
    Press(kButton_A, 1); assert(Text(Screen, "Paused")); Snapshot("t-paused");
    Wait(100000, 1000); assert(!Alarm);
    Press(kButton_A, 1); assert(UntilAlarm(10) == 2);
    Wait(299000, 20); assert(Alarm); Wait(1100, 20); assert(!Alarm);     // quiet after 5 minutes, the box stays
    assert(Text(lv_layer_top(), "Time's up") && Countdown_TakesPress());
    // During a game: it beeps; opening the menu shows why and is enough to stop it.
    Press(kButton_A, 1); MenuMgr_Refresh(); Visible = false; Pass();
    assert(UntilAlarm(10) == 3 || Alarm);
    assert(!Countdown_TakesPress() && lv_obj_get_child_cnt(lv_layer_top()) == 0);
    Wait(2000, 20); assert(Alarm);
    Visible = true; Pass();
    assert(!Alarm && Text(lv_layer_top(), "Time's up") && Countdown_TakesPress() && lv_obj_get_child_cnt(lv_layer_top()) == 0);
    // Stopped from the headphones
    OpenApplication(2);
    Press(kButton_A, 1); assert(UntilAlarm(10) >= 2); Alarm = false; const int Before = Keeps; Wait(1500, 20); assert(Keeps == Before + 1); Wait(3000, 20); assert(Keeps == Before + 1);
    assert(Countdown_TakesPress());
    // Reset, held buttons, and 0 doesn't start
    Press(kButton_A, 2); Press(kButton_Start, 1); assert(Text(Screen, "Up/Down: Change\nA: Start\nB: Back"));
    Press(kButton_Right, 1); Press(kButton_Down, 3); Press(kButton_A, 1);
    assert(!Text(Screen, "A: Pause\nB: Back\nSELECT: Screen off"));
    Held = 1u << kButton_Up; Press(kButton_Up, 1); Wait(400 + 9 * 90 + 50, 10); Held = 0; Wait(1000, 20);
    Press(kButton_A, 1); const int Until = UntilAlarm(60); printf("held: %d s\n", Until); assert(Until >= 10 && Until <= 11);
    assert(Countdown_TakesPress());
    // Screen off with SELECT, only while it runs
    const uint16_t kSelect = 1u << kButton_Select;
#define SELECT() do { Held = kSelect; Wait(60, 20); Held = 0; Wait(40, 20); } while (0)
    SELECT(); assert(!ScreenOff);                               // not started
    Press(kButton_A, 1); SELECT(); assert(ScreenOff && !Text(Screen, "A: Pause\nB: Back\nSELECT: Screen off"));
    Snapshot("t-dark");
    SELECT(); assert(!ScreenOff && Text(Screen, "A: Pause\nB: Back\nSELECT: Screen off")); CheckPicture();
    SELECT(); Press(kButton_B, 1); assert(!ScreenOff && Text(Screen, "A: Pause\nB: Back\nSELECT: Screen off"));   // B only woke it
    Held = kSelect; Wait(1500, 20); Held = 0; Wait(40, 20); assert(!ScreenOff);         // held long: nothing
    SELECT(); assert(ScreenOff); Visible = false; Pass(); assert(!ScreenOff); Visible = true; Pass();   // menu closed
    SELECT(); assert(ScreenOff && UntilAlarm(30) >= 0 && !ScreenOff && Text(lv_layer_top(), "Time's up"));  // time's up: back on
    SELECT(); assert(!Alarm && !ScreenOff && lv_obj_get_child_cnt(lv_layer_top()) == 0);    // SELECT stops the alarm too
    Press(kButton_A, 1); SELECT(); assert(ScreenOff); MenuMgr_Refresh(); Pass(); assert(!ScreenOff);    // left the page
    OpenApplication(2); Press(kButton_A, 1); Press(kButton_Start, 1);
    // Longest
    Press(kButton_Left, 1); Press(kButton_Down, 1); Press(kButton_Left, 1); Press(kButton_Down, 1); Snapshot("t-long"); Press(kButton_A, 1); Wait(3600000 * 23, 60000); assert(!Alarm);
    Press(kButton_A, 1); Press(kButton_Start, 1);
    char Name[40];
    for (int L = 0; L < kNumLangs; ++L)
    {
        OSD_SetLanguage(L);
        OpenExtras(); Press(kButton_A, 1); snprintf(Name, sizeof(Name), "g-list-%02d", L); Snapshot(Name);
        Press(kButton_Up, 1); snprintf(Name, sizeof(Name), "g-score-%02d", L); Snapshot(Name);
        Press(kButton_B, 1); snprintf(Name, sizeof(Name), "g-back-%02d", L); Snapshot(Name);
        OpenApplication(2);
        snprintf(Name, sizeof(Name), "t-set-%02d", L); Snapshot(Name);
        Press(kButton_A, 1); snprintf(Name, sizeof(Name), "t-run-%02d", L); Snapshot(Name);
        Press(kButton_A, 1); snprintf(Name, sizeof(Name), "t-pause-%02d", L); Snapshot(Name);
        Press(kButton_Start, 1); Press(kButton_B, 1);
        snprintf(Name, sizeof(Name), "t-list-%02d", L); Snapshot(Name);
        Press(kButton_Up, 1); Press(kButton_A, 1); Press(kButton_A, 1); lv_tick_inc(1234); Press(kButton_Start, 1);
        snprintf(Name, sizeof(Name), "s-run-%02d", L); Snapshot(Name);
        Press(kButton_A, 1); snprintf(Name, sizeof(Name), "s-stop-%02d", L); Snapshot(Name);
        Press(kButton_Start, 1);
    }
    OSD_SetLanguage(kLang_English);
    OpenApplication(2); Press(kButton_Left, 1); Press(kButton_Up, 1); Press(kButton_Right, 1); Press(kButton_Up, 1); Press(kButton_Right, 1); Press(kButton_Down, 58);   // short again
}

// Any buttons in any order.
static void TestAnything(void)
{
    for (long n = 0; n < 60000; ++n)
    {
        static const Button_t kB[] = {kButton_A, kButton_A, kButton_B, kButton_Up, kButton_Down, kButton_Left, kButton_Right, kButton_Start};
        const int r = rand() % 200;
        if (SystemShown && r < 100) Extras_OnButton(kButton_A, kButtonState_Pressed, NULL);
        else if (r < 100) Extras_OnTabButton(kB[rand() % 8], rand() % 8 ? kButtonState_Pressed : kButtonState_None, NULL);
        else if (r < 101) MenuMgr_Refresh();
        else if (r < 104) Visible = !Visible;
        else if (r < 105) { OSD_SetLanguage(rand() % kNumLangs); MenuMgr_Refresh(); }
        else if (r < 125) Held = (uint16_t)(rand() & 0xff);
        else if (r < 130 && Quiz.State != kAudioUI_QuizOff)
        {
            Quiz.Right = rand() % 6 - 1; Quiz.Picked = rand() % 6 - 1; Quiz.Round = rand() % 11; Quiz.TimeLeft = rand() % 1001;
            SetQuiz(kAudioUI_QuizLibrary + rand() % 7);
        }
        else if (r < 131) HaveQuiz = !HaveQuiz;
        lv_tick_inc(rand() % 40);
        if (rand() % 50 == 0 && Countdown_TakesPress()) assert(!Alarm);
        Pass();
        if (n % 16 == 0) lv_refr_now(NULL);
        assert(!SystemShown || (!IsFast && lv_obj_get_child_cnt(Screen) == 0 && Quiz.State == kAudioUI_QuizOff));
    }
}

int main(void)
{
    lv_init();
    OSD_Common_Init();
    static lv_disp_draw_buf_t DrawBuffer;
    lv_disp_draw_buf_init(&DrawBuffer, Buffer, NULL, 160 * 144);
    static lv_disp_drv_t Driver;
    lv_disp_drv_init(&Driver);
    Driver.hor_res = 160; Driver.ver_res = 144; Driver.draw_buf = &DrawBuffer; Driver.flush_cb = Flush;
    lv_disp_drv_register(&Driver);
    Screen = lv_scr_act();
    lv_obj_set_style_bg_color(Screen, lv_color_hex(0x000000), 0);
    DrawCtx.pScreen = Screen;
    DrawCtx.AccentColor = lv_color_hex(0xff3399);

    static const Lang_t kLangs[] = {kLang_English, kLang_German, kLang_Greek, kLang_Russian, kLang_JapaneseKana, kLang_ChineseSimplified};
    for (size_t l = 0; l < sizeof(kLangs) / sizeof(kLangs[0]); ++l)
    {
        char Name[40];
        const char *const Prefix = l == 0 ? "en" : l == 1 ? "de" : l == 2 ? "el" : l == 3 ? "ru" : l == 4 ? "kana" : "zh";
#define SHOT(What) (snprintf(Name, sizeof(Name), "q-%s-%s", What, Prefix), Snapshot(Name))
        OSD_SetLanguage(kLangs[l]);
        OpenExtras();
        assert(Text(Screen, Tr("Games")) && Text(Screen, Tr("Applications")));
        SHOT("extras");
        Press(kButton_A, 1);
        assert(Text(Screen, Tr("Song Quiz")) && Text(Screen, "Ping-Pong"));
        SHOT("0menu");
        const int Starts = QuizStarts, Stops = QuizStops;
        Press(kButton_A, 1);
        assert(QuizStarts == Starts + 1 && Extras_ClaimedButtons() != 0);
        Quiz.Library = kAudioUI_BrowseReading; Quiz.Done = 120; Quiz.Total = 299; ++Quiz.Generation;
        Pass(); SHOT("1reading");
        SetQuiz(kAudioUI_QuizTooFew); Pass(); SHOT("2toofew");
        Quiz.Round = 3; Quiz.Score = 175;
        SetQuiz(kAudioUI_QuizStarting); Pass(); SHOT("3ready");
        static const char *const kTitles[] = {"The Feels", "\u591c\u306b\u99c6\u3051\u308b", "Supercalifragilisticexpialidocious (Reprise)", "\u00bfQu\u00e9? \u2013 D\u00e9j\u00e0 Vu", "\ubd04\ub0a0"};
        for (int k = 0; k < 5; ++k) snprintf(Quiz.Titles[k], sizeof(Quiz.Titles[k]), "%s", kTitles[k]);
        Quiz.TimeLeft = 640;
        SetQuiz(kAudioUI_QuizPlaying);
        Extras_OnTabButton(kButton_A, kButtonState_Pressed, NULL);                    // not drawn yet: doesn't count
        assert(QuizAnswered == 0);
        Pass();
        assert(Text(Screen, "The Feels") && Text(Screen, "3/10") && Text(Screen, "175"));
        SHOT("4playing");
        Press(kButton_A, 1); assert(QuizAnswered == 2);
        Press(kButton_Down, 2); Press(kButton_A, 1); assert(QuizAnswered == 4);
        Press(kButton_Down, 2); Press(kButton_A, 1); assert(QuizAnswered == 1);
        QuizAnswered = 0;
        Click(kButton_Start); Click(kButton_Select);                    // nothing
        Held = (1u << kButton_Start) | (1u << kButton_Select); for (int k = 0; k < 400; ++k) Pass();
        Held = 0; Pass();
        assert(Quiz.State == kAudioUI_QuizPlaying && Text(Screen, "The Feels"));
        const int Pauses = QuizPauses;
        Press(kButton_B, 1); assert(QuizPauses == Pauses + 1 && QuizStops == Stops);
        Quiz.Right = 1; Quiz.Picked = 1; Quiz.Points = 85; Quiz.Score = 260; snprintf(Quiz.Artist, sizeof(Quiz.Artist), "YOASOBI");
        SetQuiz(kAudioUI_QuizAnswer); Pass(); SHOT("5right");
        assert(Text(Screen, "YOASOBI") && Text(Screen, "260"));
        const int Nexts = QuizNexts;
        Press(kButton_A, 1); assert(QuizNexts == Nexts + 1);
        Quiz.Picked = 0; Quiz.Points = 0; ++Quiz.Generation; Pass(); SHOT("6wrong");
        assert(Text(Screen, Tr("Wrong")));
        Quiz.Picked = -1; Quiz.TimeLeft = 0; ++Quiz.Generation; Pass(); SHOT("7time");
        assert(Text(Screen, Tr("Time's up")));
        snprintf(Quiz.Message, sizeof(Quiz.Message), "Headphones disconnected");
        SetQuiz(kAudioUI_QuizPaused); Pass(); SHOT("8paused");
        Press(kButton_A, 1); assert(QuizNexts == Nexts + 2);
        // The menu closed: paused, and still there afterwards.
        Visible = false; lv_tick_inc(700); Pass(); lv_tick_inc(700); Pass();
        assert(QuizPauses > Pauses + 1 && QuizStops == Stops);
        Visible = true;
        Quiz.Score = Quiz.Best = 680; Quiz.Correct = 8; Quiz.NewBest = l % 2 == 0; Quiz.Best = l % 2 ? 720 : 680;
        SetQuiz(kAudioUI_QuizOver); Pass(); SHOT("9over");
        assert(Text(Screen, "8/10") && !Text(Screen, "3/10"));
        const int Before = QuizStarts;
        Press(kButton_A, 1); assert(QuizStarts == Before + 1);
        SetQuiz(kAudioUI_QuizOver); Pass();
        Press(kButton_Down, 1); Press(kButton_A, 1);                    // Back
        assert(QuizStops == Stops + 1 && Text(Screen, Tr("Song Quiz")) && Extras_ClaimedButtons() == 0);
        // Leaving the tab in the middle of it
        Press(kButton_A, 1);
        MenuMgr_Refresh();
        assert(QuizStops == Stops + 2);
        Pass();
    }
    MenuMgr_Refresh();
    TestPingPong();
    TestHighScores();
    TestStopwatch();
    TestTimer();
    TestAnything();
    puts("PASS: Extras: lists, Song Quiz, Ping-Pong, calculator screen, high scores, stopwatch, timer");
    return 0;
}
