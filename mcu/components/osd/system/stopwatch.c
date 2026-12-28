#include "stopwatch.h"

#include "osd.h"
#include "px_draw.h"

#include <stdio.h>
#include <string.h>

enum {
    kShownLaps = 4,
    kDigitW = 17, kDigitH = 32, kStroke = 3, kDigitStep = 21, kColonStep = 9,
    kTimeW = 6 * kDigitStep + 2 * kColonStep, kTimeX = (kOSD_Width_px - kTimeW) / 2 + 2, kTimeY = 10,
    kLapsY = 50, kLapStep = 13, kHintY = 112,
    kHour_ms = 3600 * 1000,
    kMost_ms = 100 * kHour_ms - 1,      // 99:59:59: it stops there
};

static struct {
    bool Running;
    uint32_t Before_ms, Since;          // counted before the last start, and when that was
    uint32_t LastLap_ms;                // the time at the last lap
    unsigned Laps;
    struct { uint32_t Lap_ms, Total_ms; } Lap[kShownLaps];      // the newest first
} W;                                    // kept until switched off

static struct {
    lv_obj_t *pScreen;                  // NULL: not shown
    lv_obj_t *pLaps[kShownLaps], *pHint;
    char Time[12];
    bool Shown;
} Ui;

static uint32_t Now_ms(void)
{
    const uint32_t Time = W.Before_ms + (W.Running ? lv_tick_elaps(W.Since) : 0);
    if (Time <= kMost_ms) return Time;
    W.Running = false;
    return W.Before_ms = kMost_ms;
}

// Minutes, seconds, hundredths; from an hour on hours, minutes, seconds.
static void Format(uint32_t Time_ms, char *pOut, size_t Size, bool Big)
{
    const unsigned Seconds = (unsigned)(Time_ms / 1000);
    if (Time_ms >= kHour_ms) snprintf(pOut, Size, "%02u:%02u:%02u", Seconds / 3600, Seconds / 60 % 60, Seconds % 60);
    else snprintf(pOut, Size, Big ? "%02u:%02u.%02u" : "%u:%02u.%02u", Seconds / 60, Seconds % 60, (unsigned)(Time_ms / 10 % 100));
}

static void Paint(lv_event_t *pEvent)
{
    lv_draw_ctx_t *const pDraw = lv_event_get_draw_ctx(pEvent);
    const lv_color_t White = lv_color_hex(0xffffff);
    int X = kTimeX;
    for (const char *p = Ui.Time; *p != '\0'; ++p)
    {
        if (*p == '.') Px_Fill(pDraw, X + 1, kTimeY + kDigitH - kStroke, kStroke, kStroke, White);
        else Px_CharSized(pDraw, X, kTimeY, *p == ':' ? kColonStep - 4 : kDigitW, kDigitH, kStroke, *p, White);
        X += *p == ':' || *p == '.' ? kColonStep : kDigitStep;
    }
}

static bool Open(void)
{
    memset(&Ui, 0, sizeof(Ui));
    return true;
}

static void Draw(lv_obj_t *pScreen, lv_color_t Accent)
{
    (void)Accent;
    if (Ui.pScreen == NULL)
    {
        Ui.pScreen = Px_Screen(pScreen, Paint);
        for (int k = 0; k < kShownLaps; ++k) Ui.pLaps[k] = Px_Label(Ui.pScreen, kLapsY + k * kLapStep, k == 0 ? 0xffffff : 0x999999);
        Ui.pHint = Px_Label(Ui.pScreen, kHintY, 0x999999);
    }
    const uint32_t Time = Now_ms();
    char Text[sizeof(Ui.Time)];
    Format(Time, Text, sizeof(Text), true);
    if (strcmp(Text, Ui.Time) != 0)
    {
        memcpy(Ui.Time, Text, sizeof(Text));
        Px_Changed(Ui.pScreen, 0, kTimeY, kOSD_Width_px, kDigitH);
        if (Time == kMost_ms) Ui.Shown = false;
    }
    if (Ui.Shown) return;
    Ui.Shown = true;
    for (int k = 0; k < kShownLaps; ++k)
    {
        char Lap[12], Total[12], Line[40];
        Line[0] = '\0';
        if ((unsigned)k < W.Laps)
        {
            Format(W.Lap[k].Lap_ms, Lap, sizeof(Lap), false);
            Format(W.Lap[k].Total_ms, Total, sizeof(Total), false);
            snprintf(Line, sizeof(Line), "%u   %s   %s", W.Laps - (unsigned)k, Lap, Total);
        }
        Px_SetLabel(Ui.pLaps[k], Line);
    }
    Px_SetLabel(Ui.pHint, Tr(W.Running ? "A: Stop\nSTART: Lap" : Time > 0 ? "A: Start\nSTART: Reset" : "A: Start\nB: Back"));
}

static bool OnButton(Button_t Button)
{
    if (Button == kButton_B) return false;
    const uint32_t Time = Now_ms();
    if (Button == kButton_A && Time < kMost_ms)
    {
        W.Before_ms = Time;
        W.Since = lv_tick_get();
        W.Running = !W.Running;
    }
    else if (Button == kButton_Start && W.Running)
    {
        memmove(&W.Lap[1], &W.Lap[0], sizeof(W.Lap) - sizeof(W.Lap[0]));
        W.Lap[0].Lap_ms = Time - W.LastLap_ms;
        W.Lap[0].Total_ms = W.LastLap_ms = Time;
        ++W.Laps;
    }
    else if (Button == kButton_Start) memset(&W, 0, sizeof(W));
    Ui.Shown = false;
    return true;
}

static void Close(void)
{
    if (Ui.pScreen != NULL) lv_obj_del(Ui.pScreen);
    Ui.pScreen = NULL;
}

const ExtrasApp_t Stopwatch_App = {
    .pName = "Stopwatch",
    .pHint = "Goes on counting when you leave it",
    .Buttons = 1u << kButton_Start,
    .Open = Open,
    .Draw = Draw,
    .OnButton = OnButton,
    .Close = Close,
};
