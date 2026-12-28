#include "ping_pong.h"

#include "osd.h"
#include "px_draw.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

enum {
    kTop = 25, kBottom = 141,           // the field, between its two lines
    kPaddleW = 3, kPaddleH = 20,
    kLeftX = 7, kRightX = kOSD_Width_px - 7 - kPaddleW,
    kBall = 4,
    kNetX = kOSD_Width_px / 2 - 1,
    kScoreY = 3, kScoreX = 56,          // (and as far from the right)
    kWin = 7,

    kStep_ms = 4,                       // the ball never moves more than a pixel at once
    kMaxFrame_ms = 60,                  // a longer gap: the game waits instead of jumping
    kServe_ms = 900,
    kHidden_ms = 300,                   // menu closed this long: pause
};

// Pixels a second
static const float kFirstSpeed = 85, kTopSpeed = 205, kFaster = 1.07f;
static const float kPlayerSpeed = 125;
static const float kSteepest = 0.95f;   // up or down, of the speed across

typedef enum { kLevel_Easy, kLevel_Normal, kLevel_Hard, kNumLevels } Level_t;
static const struct { const char *pName; float Speed; int Miss; } kLevels[kNumLevels] = {
    [kLevel_Easy]   = { "Easy",   45, 13 },
    [kLevel_Normal] = { "Normal", 70, 11 },
    [kLevel_Hard]   = { "Hard",   105, 8 },
};

typedef enum { kState_Start, kState_Serve, kState_Playing, kState_Paused, kState_Over } State_t;

static struct {
    lv_obj_t *pScreen;                  // NULL: not shown
    lv_obj_t *pText, *pHint;
    lv_color_t Accent;
    State_t State, Before;              // Before: what a pause goes back to
    bool Shown;                         // the texts are the state's
    uint8_t Score[2];                   // the player's, the Chromatic's
    float PaddleY[2], BallX, BallY, SpeedX, SpeedY;
    float Aim;                          // where on its paddle the Chromatic wants the ball
    uint32_t Last, Rest, ServeLeft, HiddenSince;
    int DrawnPaddle[2], DrawnBallX, DrawnBallY;
    uint32_t Random;
    uint32_t Frames, Worst, PlayTime;   // how smoothly it ran (for the log)
} G;
static Level_t Level = kLevel_Normal;   // kept until switched off

static int Random(int From, int To)
{
    G.Random = G.Random * 1664525u + 1013904223u;
    return From + (int)((G.Random >> 12) % (uint32_t)(To - From + 1));
}

static void Enter(State_t State)
{
    G.State = State;
    G.Shown = false;
    G.Last = lv_tick_get();
    G.Rest = 0;
    OSD_SetFast(State == kState_Serve || State == kState_Playing);
}

// ---------------------------------------------------------------------------
// The game
// ---------------------------------------------------------------------------
static void NewAim(void)
{
    G.Aim = (float)Random(-kLevels[Level].Miss, kLevels[Level].Miss);
}

// The ball waits in the middle, then goes to Side (0: the player).
static void Serve(int Side)
{
    G.BallX = (kOSD_Width_px - kBall) / 2.0f;
    G.BallY = (float)Random(kTop + 30, kBottom - 30 - kBall);
    G.SpeedX = Side == 0 ? -kFirstSpeed : kFirstSpeed;
    G.SpeedY = kFirstSpeed * (float)Random(-60, 60) / 100;
    G.ServeLeft = kServe_ms;
    NewAim();
    Enter(kState_Serve);
}

static void NewGame(void)
{
    G.Score[0] = G.Score[1] = 0;
    G.PaddleY[0] = G.PaddleY[1] = (kTop + kBottom - kPaddleH) / 2.0f;
    G.Frames = G.Worst = G.PlayTime = 0;
    Px_Changed(G.pScreen, 0, 0, kOSD_Width_px, kOSD_Height_px);
    Serve(Random(0, 1));
}

// (noinline: else GCC 13.2 for the ESP32 stops with an internal error)
static __attribute__((noinline)) void MovePaddle(int Side, float By)
{
    float Y = G.PaddleY[Side] + By;
    if (Y < kTop) Y = kTop;
    if (Y > kBottom - kPaddleH) Y = kBottom - kPaddleH;
    G.PaddleY[Side] = Y;
}

static void MovePaddles(float Seconds)
{
    const uint16_t Held = Button_GetHeld();
    const bool Up = (Held & (1u << kButton_Up)) != 0, Down = (Held & (1u << kButton_Down)) != 0;
    if (Up != Down) MovePaddle(0, (Up ? -kPlayerSpeed : kPlayerSpeed) * Seconds);

    // The Chromatic follows the ball when it's coming, else drifts to the middle.
    const bool Coming = G.SpeedX > 0 && G.State == kState_Playing;
    const float Target = Coming ? G.BallY + kBall / 2.0f + G.Aim : (kTop + kBottom) / 2.0f;
    const float Off = Target - (G.PaddleY[1] + kPaddleH / 2.0f);
    const float Most = kLevels[Level].Speed * Seconds * (Coming ? 1.0f : 0.5f);
    MovePaddle(1, Off > Most ? Most : Off < -Most ? -Most : Off);
}

static void Hit(int Side)
{
    // The further from the paddle's middle, the steeper.
    float Off = (G.BallY + kBall / 2.0f - (G.PaddleY[Side] + kPaddleH / 2.0f)) / ((kPaddleH + kBall) / 2.0f);
    if (Off > 1) Off = 1;
    if (Off < -1) Off = -1;
    float Speed = (G.SpeedX < 0 ? -G.SpeedX : G.SpeedX) * kFaster;
    if (Speed > kTopSpeed) Speed = kTopSpeed;
    G.SpeedX = Side == 0 ? Speed : -Speed;
    G.SpeedY = Off * kSteepest * Speed;
    if (Side == 0) NewAim();
}

static bool Meets(int Side)
{
    return G.BallY + kBall > G.PaddleY[Side] && G.BallY < G.PaddleY[Side] + kPaddleH;
}

static void MoveBall(float Seconds)
{
    const float Before = G.BallX;
    G.BallX += G.SpeedX * Seconds;
    G.BallY += G.SpeedY * Seconds;
    if (G.BallY < kTop) { G.BallY = kTop; if (G.SpeedY < 0) G.SpeedY = -G.SpeedY; }
    if (G.BallY > kBottom - kBall) { G.BallY = kBottom - kBall; if (G.SpeedY > 0) G.SpeedY = -G.SpeedY; }

    // A paddle counts only at its front: past it, the ball is lost.
    const float Left = kLeftX + kPaddleW, Right = kRightX - kBall;
    if (G.SpeedX < 0 && Before >= Left && G.BallX < Left && Meets(0)) { G.BallX = Left; Hit(0); }
    else if (G.SpeedX > 0 && Before <= Right && G.BallX > Right && Meets(1)) { G.BallX = Right; Hit(1); }

    const int Winner = G.BallX <= -kBall ? 1 : G.BallX >= kOSD_Width_px ? 0 : -1;
    if (Winner < 0) return;
    ++G.Score[Winner];
    Px_Changed(G.pScreen, 0, 0, kOSD_Width_px, kTop - 1);
    if (G.Score[Winner] >= kWin) Enter(kState_Over);
    else Serve(1 - Winner);
}

static void Play(void)
{
    const uint32_t Now = lv_tick_get(), Gap = Now - G.Last;
    G.Last = Now;
    ++G.Frames;
    G.PlayTime += Gap;
    if (Gap > G.Worst) G.Worst = Gap;
    G.Rest += Gap < kMaxFrame_ms ? Gap : kMaxFrame_ms;
    while (G.Rest >= kStep_ms && (G.State == kState_Serve || G.State == kState_Playing))
    {
        G.Rest -= kStep_ms;
        MovePaddles(kStep_ms / 1000.0f);
        if (G.State == kState_Playing) MoveBall(kStep_ms / 1000.0f);
        else if (G.ServeLeft > kStep_ms) G.ServeLeft -= kStep_ms;
        else G.State = kState_Playing;      // (the same picture: no Enter)
    }
}

static void Pause(void)
{
    if (G.State != kState_Serve && G.State != kState_Playing) return;
    G.Before = G.State;
    Enter(kState_Paused);
}

// ---------------------------------------------------------------------------
// The screen
// ---------------------------------------------------------------------------
static int Pixel(float Position) { return (int)(Position + 8.5f) - 8; }     // (a ball leaving is below 0)

static void Paint(lv_event_t *pEvent)
{
    lv_draw_ctx_t *const pDraw = lv_event_get_draw_ctx(pEvent);
    const lv_color_t White = lv_color_hex(0xffffff), Grey = lv_color_hex(0x666666);
    Px_Char(pDraw, kScoreX, kScoreY, (char)('0' + G.Score[0]), White);
    Px_Char(pDraw, kOSD_Width_px - kScoreX - kPx_CharW, kScoreY, (char)('0' + G.Score[1]), White);
    Px_Fill(pDraw, 0, kTop - 2, kOSD_Width_px, 1, G.Accent);
    Px_Fill(pDraw, 0, kBottom + 1, kOSD_Width_px, 1, G.Accent);
    for (int Y = kTop + 2; Y < kBottom - 2; Y += 8) Px_Fill(pDraw, kNetX, Y, 2, 4, Grey);
    Px_Fill(pDraw, kLeftX, G.DrawnPaddle[0], kPaddleW, kPaddleH, White);
    Px_Fill(pDraw, kRightX, G.DrawnPaddle[1], kPaddleW, kPaddleH, White);
    if (G.State == kState_Serve || G.State == kState_Playing || G.State == kState_Paused)
        Px_Fill(pDraw, G.DrawnBallX, G.DrawnBallY, kBall, kBall, White);
}

static void ShowTexts(void)
{
    char Text[120];
    const char *pHint = "";
    Text[0] = '\0';
    switch (G.State)
    {
        case kState_Start:
            snprintf(Text, sizeof(Text), "%s\n\n< %s >", PingPong_App.pName, Tr(kLevels[Level].pName));
            pHint = Tr("A: Play   B: Back");
            break;
        case kState_Paused:
            snprintf(Text, sizeof(Text), "%s", Tr("Paused"));
            pHint = Tr("A: Continue   B: Quit");
            break;
        case kState_Over:
            snprintf(Text, sizeof(Text), "%s", Tr(G.Score[0] > G.Score[1] ? "You win!" : "You lose"));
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
    G.PaddleY[0] = G.PaddleY[1] = (kTop + kBottom - kPaddleH) / 2.0f;
    Enter(kState_Start);
    return true;
}

static void Draw(lv_obj_t *pScreen, lv_color_t Accent)
{
    if (G.pScreen == NULL)
    {
        G.Accent = Accent;
        G.pScreen = Px_Screen(pScreen, Paint);
        G.pText = Px_Label(G.pScreen, 48, 0xffffff);
        G.pHint = Px_Label(G.pScreen, 104, 0x999999);
    }
    if (OSD_IsVisible()) G.HiddenSince = 0;
    else if (G.HiddenSince == 0) G.HiddenSince = lv_tick_get() | 1;
    else if (lv_tick_elaps(G.HiddenSince) >= kHidden_ms) Pause();

    if (G.State == kState_Serve || G.State == kState_Playing) Play();
    int X[2] = { kLeftX, kRightX };
    for (int k = 0; k < 2; ++k) Px_Moved(G.pScreen, &X[k], &G.DrawnPaddle[k], X[k], Pixel(G.PaddleY[k]), kPaddleW, kPaddleH);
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
            if (Button == kButton_Left || Button == kButton_Right)
            {
                Level = (Level_t)((Level + (Button == kButton_Left ? kNumLevels - 1 : 1)) % kNumLevels);
                G.Shown = false;
            }
            if (Button == kButton_A && G.pScreen != NULL) NewGame();
            return Button != kButton_B;
        case kState_Paused:
            if (Button == kButton_A) Enter(G.Before);
            return Button != kButton_B;
        case kState_Over:
            if (Button == kButton_A) NewGame();
            if (Button == kButton_B) Enter(kState_Start);       // (another level, maybe)
            return true;
        default:
            if (Button == kButton_B || Button == kButton_Start) Pause();
            return true;
    }
}

static void Close(void)
{
    OSD_SetFast(false);
    if (G.Frames > 0)
        printf("PINGPONG %u:%u, %u frames, every %u ms, longest %u ms\n", G.Score[0], G.Score[1], (unsigned)G.Frames,
               (unsigned)(G.PlayTime / G.Frames), (unsigned)G.Worst);
    if (G.pScreen != NULL) lv_obj_del(G.pScreen);
    G.pScreen = NULL;
}

const ExtrasApp_t PingPong_App = {
    .pName = "Ping-Pong",
    .OwnName = true,
    .pHint = "Up/Down: Move. First to 7 points wins",
    .Buttons = 1u << kButton_Start,
    .Open = Open,
    .Draw = Draw,
    .OnButton = OnButton,
    .Close = Close,
};
