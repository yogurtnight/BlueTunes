#include "bricks.h"

#include "high_scores.h"
#include "osd.h"
#include "px_draw.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

enum {
    kTop = 24,                          // the field starts here, under its line
    kBottom = kOSD_Height_px,           // a ball down here is lost
    kColumns = 10, kRows = 6,
    kBrickW = kOSD_Width_px / kColumns, kBrickH = 7,    // with the gap
    kWallY = kTop + 10,
    kPaddleY = 134, kPaddleW = 28, kPaddleH = 3,
    kBall = 4,
    kLives = 3,
    kScoreY = 3,

    kStep_ms = 4,                       // the ball moves about a pixel at once
    kMaxFrame_ms = 60,                  // a longer gap: the game waits instead of jumping
    kHidden_ms = 300,                   // menu closed this long: pause
};

// Pixels a second. The ball's is up and down; across, it depends on where it met the paddle.
static const float kFirstSpeed = 85, kSpeedPerLevel = 8, kTopFirstSpeed = 125, kTopSpeed = 175, kFaster = 1.02f;
static const float kPlayerSpeed = 150;
static const float kFlattest = 1.1f;

typedef enum { kState_Start, kState_Ready, kState_Playing, kState_Paused, kState_Over } State_t;

static struct {
    lv_obj_t *pScreen;                  // NULL: not shown
    lv_obj_t *pText, *pHint;
    lv_color_t Accent;
    State_t State, Before;              // Before: what a pause goes back to
    bool Shown;                         // the texts are the state's
    bool NewBest;
    uint16_t Best;
    uint32_t Score;
    uint8_t Lives;
    unsigned Level;                     // from 1
    uint16_t Wall[kRows];               // bit k: the brick in column k is there
    float PaddleX, BallX, BallY, SpeedX, SpeedY;
    uint32_t Last, Rest, HiddenSince;
    int DrawnPaddle, DrawnBallX, DrawnBallY;
    uint32_t Random;
    uint32_t Frames, Worst, PlayTime;   // how smoothly it ran (for the log)
} G;

static float Random(float From, float To)
{
    G.Random = G.Random * 1664525u + 1013904223u;
    return From + (To - From) * (float)(G.Random >> 16) / 65536.0f;
}

static void Enter(State_t State)
{
    G.State = State;
    G.Shown = false;
    G.Last = lv_tick_get();
    G.Rest = 0;
    OSD_SetFast(State == kState_Ready || State == kState_Playing);
}

// ---------------------------------------------------------------------------
// The game
// ---------------------------------------------------------------------------
static void BuildWall(void)
{
    for (int Row = 0; Row < kRows; ++Row)
    {
        uint16_t Bricks = 0x3ff;
        switch ((G.Level - 1) % 5)
        {
            case 1: if (Row == 2 || Row == 3) Bricks = 0x303; break;            // a window
            case 2: Bricks = Row % 2 ? 0x2aa : 0x155; break;                    // checkered
            case 3: Bricks = (uint16_t)(0x3ff & (0x3ff << Row) & (0x3ff >> Row)); if (Row == 5) Bricks = 0x201; break;  // a funnel
            case 4: Bricks = 0x1b6; if (Row == 0) Bricks = 0x3ff; break;        // pillars
            default: break;
        }
        G.Wall[Row] = Bricks;
    }
}

static float FirstSpeed(void)
{
    const float Speed = kFirstSpeed + kSpeedPerLevel * (float)(G.Level - 1);
    return Speed < kTopFirstSpeed ? Speed : kTopFirstSpeed;
}

static __attribute__((noinline)) void BallOnPaddle(void)
{
    G.BallX = G.PaddleX + (kPaddleW - kBall) / 2.0f;
    G.BallY = kPaddleY - kBall;
}

static void GetReady(void)
{
    BallOnPaddle();
    Enter(kState_Ready);
}

static void NewLevel(void)
{
    ++G.Level;
    BuildWall();
    Px_Changed(G.pScreen, 0, 0, kOSD_Width_px, kOSD_Height_px);
    GetReady();
}

static void NewGame(void)
{
    G.Score = 0;
    G.Lives = kLives;
    G.Level = 0;
    G.PaddleX = (kOSD_Width_px - kPaddleW) / 2.0f;
    G.Frames = G.Worst = G.PlayTime = 0;
    NewLevel();
}

static __attribute__((noinline)) void MovePaddle(float Seconds)
{
    const uint16_t Held = Button_GetHeld();
    const bool Left = (Held & (1u << kButton_Left)) != 0, Right = (Held & (1u << kButton_Right)) != 0;
    if (Left == Right) return;
    float X = G.PaddleX + (Left ? -kPlayerSpeed : kPlayerSpeed) * Seconds;
    if (X < 0) X = 0;
    if (X > kOSD_Width_px - kPaddleW) X = kOSD_Width_px - kPaddleW;
    G.PaddleX = X;
}

static int Pixel(float Position) { return (int)(Position + 8.5f) - 8; }     // (a lost ball may be past the edge)

// Takes out a brick the ball is in.
static bool HitBrick(void)
{
    const int X = Pixel(G.BallX), Y = Pixel(G.BallY);
    if (Y >= kWallY + kRows * kBrickH || Y + kBall <= kWallY) return false;
    for (int k = 0; k < 4; ++k)         // the ball's corners
    {
        const int CornerX = X + (k & 1 ? kBall - 1 : 0), CornerY = Y + (k & 2 ? kBall - 1 : 0) - kWallY;
        if (CornerX < 0 || CornerX >= kOSD_Width_px || CornerY < 0) continue;
        const int Row = CornerY / kBrickH, Column = CornerX / kBrickW;
        if (Row >= kRows || (G.Wall[Row] & (1u << Column)) == 0) continue;
        G.Wall[Row] &= (uint16_t)~(1u << Column);
        G.Score += (uint32_t)(10 * (kRows - Row));      // the higher up, the more
        if (G.Score > UINT16_MAX) G.Score = UINT16_MAX;
        Px_Changed(G.pScreen, Column * kBrickW, kWallY + Row * kBrickH, kBrickW, kBrickH);
        Px_Changed(G.pScreen, 0, 0, kOSD_Width_px, kTop - 2);
        return true;
    }
    return false;
}

static bool WallIsGone(void)
{
    for (int Row = 0; Row < kRows; ++Row)
        if (G.Wall[Row] != 0) return false;
    return true;
}

static __attribute__((noinline)) void HitPaddle(void)
{
    // The further from the paddle's middle, the flatter.
    float Off = (G.BallX + kBall / 2.0f - (G.PaddleX + kPaddleW / 2.0f)) / ((kPaddleW + kBall) / 2.0f);
    if (Off > 1) Off = 1;
    if (Off < -1) Off = -1;
    float Speed = G.SpeedY * kFaster;
    if (Speed > kTopSpeed) Speed = kTopSpeed;
    G.SpeedY = -Speed;
    G.SpeedX = (Off * kFlattest + Random(-0.04f, 0.04f)) * Speed;
}

static __attribute__((noinline)) void MoveBall(float Seconds)
{
    // Across, then down: so it's clear which side of a brick it met.
    const float OldX = G.BallX, OldY = G.BallY;
    G.BallX += G.SpeedX * Seconds;
    if (G.BallX < 0) { G.BallX = 0; G.SpeedX = -G.SpeedX; }
    else if (G.BallX > kOSD_Width_px - kBall) { G.BallX = kOSD_Width_px - kBall; G.SpeedX = -G.SpeedX; }
    else if (HitBrick()) { G.BallX = OldX; G.SpeedX = -G.SpeedX; }

    G.BallY += G.SpeedY * Seconds;
    if (G.BallY < kTop) { G.BallY = kTop; if (G.SpeedY < 0) G.SpeedY = -G.SpeedY; }
    else if (HitBrick()) { G.BallY = OldY; G.SpeedY = -G.SpeedY; }

    const float Front = kPaddleY - kBall;
    if (G.SpeedY > 0 && OldY <= Front && G.BallY > Front && G.BallX + kBall > G.PaddleX && G.BallX < G.PaddleX + kPaddleW)
    {
        G.BallY = Front;
        HitPaddle();
    }
}

static void AfterMove(void)
{
    if (WallIsGone()) NewLevel();
    else if (G.BallY >= kBottom)
    {
        --G.Lives;
        Px_Changed(G.pScreen, 0, 0, kOSD_Width_px, kTop - 2);
        if (G.Lives > 0) { GetReady(); return; }
        G.NewBest = HighScores_Report(kHighScore_Bricks, (uint16_t)G.Score);
        if (G.NewBest) G.Best = (uint16_t)G.Score;
        Enter(kState_Over);
    }
}

static void Play(void)
{
    const uint32_t Now = lv_tick_get(), Gap = Now - G.Last;
    G.Last = Now;
    ++G.Frames;
    G.PlayTime += Gap;
    if (Gap > G.Worst) G.Worst = Gap;
    G.Rest += Gap < kMaxFrame_ms ? Gap : kMaxFrame_ms;
    while (G.Rest >= kStep_ms && (G.State == kState_Ready || G.State == kState_Playing))
    {
        G.Rest -= kStep_ms;
        MovePaddle(kStep_ms / 1000.0f);
        if (G.State == kState_Ready) { BallOnPaddle(); continue; }
        MoveBall(kStep_ms / 1000.0f);
        AfterMove();
    }
}

static __attribute__((noinline)) void Launch(void)
{
    Enter(kState_Playing);
    G.SpeedY = -FirstSpeed();
    G.SpeedX = -G.SpeedY * Random(0.25f, 0.7f);
    if (Random(0, 1) < 0.5f) G.SpeedX = -G.SpeedX;
}

static void Pause(void)
{
    if (G.State != kState_Ready && G.State != kState_Playing) return;
    G.Before = G.State;
    Enter(kState_Paused);
}

// ---------------------------------------------------------------------------
// The screen
// ---------------------------------------------------------------------------
static void Paint(lv_event_t *pEvent)
{
    static const uint32_t kColors[kRows] = { 0xff4444, 0xff9933, 0xffdd33, 0x55cc55, 0x44aaff, 0xaa77ff };
    lv_draw_ctx_t *const pDraw = lv_event_get_draw_ctx(pEvent);
    const lv_color_t White = lv_color_hex(0xffffff);
    char Text[8];
    snprintf(Text, sizeof(Text), "%u", (unsigned)G.Score);
    for (int k = (int)strlen(Text), X = kOSD_Width_px - 4 - kPx_CharW; k-- > 0; X -= kPx_CharStep) Px_Char(pDraw, X, kScoreY, Text[k], White);
    // The balls that are left, with the one in play
    for (int k = 0; k < G.Lives; ++k) Px_Fill(pDraw, 5 + k * 9, kScoreY + 7, kBall, kBall, White);
    Px_Fill(pDraw, 0, kTop - 2, kOSD_Width_px, 1, G.Accent);
    for (int Row = 0; Row < kRows; ++Row)
        for (int Column = 0; Column < kColumns; ++Column)
            if ((G.Wall[Row] & (1u << Column)) != 0)
                Px_Fill(pDraw, Column * kBrickW, kWallY + Row * kBrickH, kBrickW - 1, kBrickH - 1, lv_color_hex(kColors[Row]));
    Px_Fill(pDraw, G.DrawnPaddle, kPaddleY, kPaddleW, kPaddleH, White);
    if (G.State != kState_Start && G.State != kState_Over) Px_Fill(pDraw, G.DrawnBallX, G.DrawnBallY, kBall, kBall, White);
}

static void ShowTexts(void)
{
    char Text[120];
    const char *pHint = "";
    Text[0] = '\0';
    switch (G.State)
    {
        case kState_Start:
            if (G.Best > 0) snprintf(Text, sizeof(Text), "%s\n%s: %u", Bricks_App.pName, Tr("Best"), G.Best);
            else snprintf(Text, sizeof(Text), "%s", Bricks_App.pName);
            pHint = Tr("A: Play   B: Back");
            break;
        case kState_Ready:
            snprintf(Text, sizeof(Text), Tr("Level %u"), G.Level);
            pHint = Tr("A: Launch the ball");
            break;
        case kState_Paused:
            snprintf(Text, sizeof(Text), "%s", Tr("Paused"));
            pHint = Tr("A: Continue   B: Quit");
            break;
        case kState_Over:
            snprintf(Text, sizeof(Text), "%s\n%s: %u", Tr(G.NewBest ? "New best!" : "Game over"), Tr("Best"), G.Best);
            pHint = Tr("A: Play   B: Back");
            break;
        default:
            break;
    }
    Px_SetLabel(G.pText, Text);
    Px_SetLabel(G.pHint, pHint);
}

static bool Open(void)
{
    memset(&G, 0, sizeof(G));
    G.Random = lv_tick_get() * 2654435761u;
    G.Best = HighScores_Get(kHighScore_Bricks);
    G.PaddleX = (kOSD_Width_px - kPaddleW) / 2.0f;
    G.Level = 1;
    BuildWall();
    Enter(kState_Start);
    return true;
}

static void Draw(lv_obj_t *pScreen, lv_color_t Accent)
{
    if (G.pScreen == NULL)
    {
        G.Accent = Accent;
        G.pScreen = Px_Screen(pScreen, Paint);
        G.pText = Px_Label(G.pScreen, 82, 0xffffff);
        G.pHint = Px_Label(G.pScreen, 114, 0x999999);
    }
    if (OSD_IsVisible()) G.HiddenSince = 0;
    else if (G.HiddenSince == 0) G.HiddenSince = lv_tick_get() | 1;
    else if (lv_tick_elaps(G.HiddenSince) >= kHidden_ms) Pause();

    if (G.State == kState_Ready || G.State == kState_Playing) Play();
    int PaddleY = kPaddleY;
    Px_Moved(G.pScreen, &G.DrawnPaddle, &PaddleY, Pixel(G.PaddleX), kPaddleY, kPaddleW, kPaddleH);
    Px_Moved(G.pScreen, &G.DrawnBallX, &G.DrawnBallY, Pixel(G.BallX), Pixel(G.BallY), kBall, kBall);
    if (!G.Shown)
    {
        G.Shown = true;
        ShowTexts();
        lv_obj_move_foreground(G.pScreen);
        lv_obj_invalidate(G.pScreen);
    }
}

static bool OnButton(Button_t Button)
{
    switch (G.State)
    {
        case kState_Start:
            if (Button == kButton_A && G.pScreen != NULL) NewGame();
            return Button != kButton_B;
        case kState_Paused:
            if (Button == kButton_A) Enter(G.Before);
            return Button != kButton_B;
        case kState_Over:
            if (Button == kButton_A) NewGame();
            return Button != kButton_B;
        case kState_Ready:
            if (Button == kButton_A) { Launch(); return true; }
            // fall through
        default:
            if (Button == kButton_B || Button == kButton_Start) Pause();
            return true;
    }
}

static void Close(void)
{
    OSD_SetFast(false);
    if (G.Frames > 0)
        printf("BRICKS %u points, level %u, %u frames, every %u ms, longest %u ms\n", (unsigned)G.Score, G.Level,
               (unsigned)G.Frames, (unsigned)(G.PlayTime / G.Frames), (unsigned)G.Worst);
    // Left in the middle of it: the points still count.
    if (G.State != kState_Over && G.Score > 0) (void)HighScores_Report(kHighScore_Bricks, (uint16_t)G.Score);
    G.Score = 0;
    if (G.pScreen != NULL) lv_obj_del(G.pScreen);
    G.pScreen = NULL;
}

const ExtrasApp_t Bricks_App = {
    .pName = "Bricks",
    .OwnName = true,
    .pHint = "Left/Right: Move. Hit all the bricks with the ball",
    .Buttons = 1u << kButton_Start,
    .Open = Open,
    .Draw = Draw,
    .OnButton = OnButton,
    .Close = Close,
};
