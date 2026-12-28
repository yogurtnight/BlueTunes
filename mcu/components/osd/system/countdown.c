#include "countdown.h"

#include "audio_ui.h"
#include "brightness.h"
#include "osd.h"
#include "px_draw.h"

#include <stdio.h>
#include <string.h>

enum {
    kDigitW = 17, kDigitH = 32, kStroke = 3, kDigitStep = 21, kColonStep = 9,
    kTimeW = 6 * kDigitStep + 2 * kColonStep, kTimeX = (kOSD_Width_px - kTimeW) / 2 + 2, kTimeY = 40,
    kFieldStep = 2 * kDigitStep + kColonStep,
    kTitleY = 12, kHintY = 92,
    kFirst_s = 5 * 60,
    kRing_ms = 5 * 60 * 1000,           // then it's quiet by itself
    kRingCheck_ms = 1000,
    kRepeatAfter_ms = 400, kRepeat_ms = 90,
    kClickMax_ms = 1000,
};

typedef enum { kState_Set, kState_Running, kState_Paused } State_t;

static struct {
    State_t State;
    uint32_t Set_s;                     // what it starts from
    uint32_t Left_ms, Since;            // left at the last start, and when that was
    bool Up;                            // the time is up and nobody has seen it yet
    bool Beeping, WasVisible;
    uint32_t UpSince, Checked;
    // SELECT isn't reported like the others: read while the menu is open.
    bool SelectHeld, SelectSpoiled;
    uint32_t SelectSince;
} T = { .Set_s = kFirst_s };            // kept until switched off

static struct {
    lv_obj_t *pScreen;                  // NULL: not shown
    lv_obj_t *pTitle, *pHint;
    lv_color_t Accent;
    int Field;                          // hours, minutes, seconds
    char Time[12];
    uint16_t Held;
    uint32_t NextRepeat;
    bool Shown;
    bool Dark;                          // SELECT while it runs: screen off, like in Now Playing
} Ui;
static lv_obj_t *pBox;                  // "time's up"

static uint32_t Left_ms(void)
{
    if (T.State == kState_Set) return T.Set_s * 1000;
    if (T.State == kState_Paused) return T.Left_ms;
    const uint32_t Gone = lv_tick_elaps(T.Since);
    return Gone < T.Left_ms ? T.Left_ms - Gone : 0;
}

// ---------------------------------------------------------------------------
// Screen off
// ---------------------------------------------------------------------------
static void SetDark(bool On)
{
    if (Ui.Dark == On) return;
    Ui.Dark = On;
    Ui.Shown = false;
    Brightness_SetScreenOff(On);
}

// SELECT stops the alarm like any other button. On its own, pressed shortly,
// it turns the screen off and on.
static void WatchSelect(bool Visible)
{
    const uint16_t Buttons = Visible ? Button_GetHeld() : 0;
    const bool Held = (Buttons & (1u << kButton_Select)) != 0, Was = T.SelectHeld;
    T.SelectHeld = Held;
    if (Held && !Was)
    {
        T.SelectSince = lv_tick_get();
        T.SelectSpoiled = Countdown_TakesPress();
    }
    if (Buttons & ~(1u << kButton_Select)) T.SelectSpoiled = true;
    if (Held || !Was || !Visible || T.SelectSpoiled || lv_tick_elaps(T.SelectSince) >= kClickMax_ms) return;
    if (Ui.Dark) SetDark(false);
    else if (Ui.pScreen != NULL && T.State == kState_Running) SetDark(true);
}

// ---------------------------------------------------------------------------
// The alarm
// ---------------------------------------------------------------------------
static void Beep(bool On)
{
    const AudioUIBackend_t *const pB = AudioUI_GetBackend();
    T.Beeping = On;
    if (pB != NULL && pB->SetAlarm != NULL) pB->SetAlarm(On);
}

static void Seen(void)
{
    if (T.Beeping) Beep(false);
    T.Up = false;
    if (pBox != NULL) lv_obj_del(pBox);
    pBox = NULL;
}

static void ShowBox(lv_obj_t *pLayer)
{
    enum { kW = 132, kH = 48 };
    pBox = lv_obj_create(pLayer);
    lv_obj_remove_style_all(pBox);
    lv_obj_set_pos(pBox, (kOSD_Width_px - kW) / 2, (kOSD_Height_px - kH) / 2);
    lv_obj_set_size(pBox, kW, kH);
    lv_obj_set_style_bg_color(pBox, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(pBox, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(pBox, lv_color_hex(0xffffff), 0);
    lv_obj_set_style_border_width(pBox, 1, 0);
    for (int k = 0; k < 2; ++k)
    {
        lv_obj_t *const pLabel = Px_Label(pBox, k == 0 ? 8 : 26, k == 0 ? 0xffffff : 0x999999);
        lv_obj_set_x(pLabel, 3);
        lv_obj_set_width(pLabel, kW - 6);
        Px_SetLabel(pLabel, Tr(k == 0 ? "Time's up" : "Press any button"));
    }
}

void Countdown_Poll(lv_obj_t *pLayer)
{
    const bool Visible = OSD_IsVisible(), Opened = Visible && !T.WasVisible;
    T.WasVisible = Visible;
    if (!Visible) SetDark(false);
    WatchSelect(Visible);
    if (T.State == kState_Running && Left_ms() == 0)
    {
        T.State = kState_Set;
        T.Up = true;
        T.UpSince = T.Checked = lv_tick_get();
        Ui.Shown = false;
        SetDark(false);
        printf("TIMER: time is up\n");
        Beep(true);
    }
    if (!T.Up) return;
    if (T.Beeping)
    {
        const AudioUIBackend_t *const pB = AudioUI_GetBackend();
        // The menu was opened to see what it is; or it has beeped enough.
        if (Opened || lv_tick_elaps(T.UpSince) >= kRing_ms) Beep(false);
        else if (lv_tick_elaps(T.Checked) >= kRingCheck_ms)
        {
            T.Checked = lv_tick_get();
            // (false: stopped from the headphones)
            if (pB != NULL && pB->KeepAlarm != NULL && !pB->KeepAlarm()) T.Beeping = false;
        }
    }
    if (Visible && pBox == NULL) ShowBox(pLayer);
}

bool Countdown_TakesPress(void)
{
    if (!T.Up || !OSD_IsVisible()) return false;
    Seen();
    return true;
}

// ---------------------------------------------------------------------------
// The screen
// ---------------------------------------------------------------------------
static void Paint(lv_event_t *pEvent)
{
    if (Ui.Dark) return;
    lv_draw_ctx_t *const pDraw = lv_event_get_draw_ctx(pEvent);
    const lv_color_t White = lv_color_hex(0xffffff);
    int X = kTimeX;
    for (const char *p = Ui.Time; *p != '\0'; ++p)
    {
        Px_CharSized(pDraw, X, kTimeY, *p == ':' ? kColonStep - 4 : kDigitW, kDigitH, kStroke, *p, White);
        X += *p == ':' ? kColonStep : kDigitStep;
    }
    if (T.State == kState_Set)
        Px_Fill(pDraw, kTimeX + Ui.Field * kFieldStep, kTimeY + kDigitH + 4, kDigitStep + kDigitW, 2, Ui.Accent);
}

// Up or down in the chosen field; the other fields stay.
static void Change(int By)
{
    static const uint32_t kUnit[3] = { 3600, 60, 1 };
    const int Most = Ui.Field == 0 ? 24 : 60;
    const uint32_t Unit = kUnit[Ui.Field];
    const int Value = (int)(T.Set_s / Unit) % Most;
    T.Set_s += (uint32_t)((Value + By + Most) % Most - Value) * Unit;
}

static void RepeatHeld(void)
{
    const uint16_t Keys = (1u << kButton_Up) | (1u << kButton_Down);
    const uint16_t Held = Button_GetHeld() & Keys;
    if (Held != Ui.Held || Held == 0 || Held == Keys || T.State != kState_Set || !OSD_IsVisible())
    {
        Ui.Held = Held;
        Ui.NextRepeat = lv_tick_get() + kRepeatAfter_ms;
        return;
    }
    if ((int32_t)(lv_tick_get() - Ui.NextRepeat) < 0) return;
    Ui.NextRepeat = lv_tick_get() + kRepeat_ms;
    Change(Held == 1u << kButton_Up ? 1 : -1);
}

static bool Open(void)
{
    memset(&Ui, 0, sizeof(Ui));
    Ui.Field = 1;
    return true;
}

static void Draw(lv_obj_t *pScreen, lv_color_t Accent)
{
    if (Ui.pScreen == NULL)
    {
        Ui.Accent = Accent;
        Ui.pScreen = Px_Screen(pScreen, Paint);
        Ui.pTitle = Px_Label(Ui.pScreen, kTitleY, 0xffffff);
        Ui.pHint = Px_Label(Ui.pScreen, kHintY, 0x999999);
    }
    RepeatHeld();
    const unsigned Left = (unsigned)((Left_ms() + 999) / 1000);     // (0 only when it's over)
    char Text[sizeof(Ui.Time)];
    snprintf(Text, sizeof(Text), "%02u:%02u:%02u", Left / 3600 % 100, Left / 60 % 60, Left % 60);
    if (strcmp(Text, Ui.Time) != 0)
    {
        memcpy(Ui.Time, Text, sizeof(Text));
        if (!Ui.Dark) Px_Changed(Ui.pScreen, 0, kTimeY, kOSD_Width_px, kDigitH);
    }
    if (Ui.Shown) return;
    Ui.Shown = true;
    Px_SetLabel(Ui.pTitle, Ui.Dark ? NULL : Tr(T.State == kState_Paused ? "Paused" : "Timer"));
    Px_SetLabel(Ui.pHint, Ui.Dark ? NULL : Tr(T.State == kState_Set ? "Up/Down: Change\nA: Start\nB: Back" :
                             T.State == kState_Running ? "A: Pause\nB: Back\nSELECT: Screen off" : "A: Continue\nSTART: Reset"));
    lv_obj_invalidate(Ui.pScreen);
}

static bool OnButton(Button_t Button)
{
    if (Ui.Dark)                        // the first press only wakes the screen
    {
        SetDark(false);
        return true;
    }
    if (Button == kButton_B) return false;
    Ui.Shown = false;
    switch (T.State)
    {
        case kState_Set:
            if (Button == kButton_Left) Ui.Field = (Ui.Field + 2) % 3;
            if (Button == kButton_Right) Ui.Field = (Ui.Field + 1) % 3;
            if (Button == kButton_Up) Change(1);
            if (Button == kButton_Down) Change(-1);
            if (Button == kButton_A && T.Set_s > 0)
            {
                T.Left_ms = T.Set_s * 1000;
                T.Since = lv_tick_get();
                T.State = kState_Running;
            }
            break;
        case kState_Running:
            if (Button != kButton_A || Left_ms() == 0) break;
            T.Left_ms = Left_ms();
            T.State = kState_Paused;
            break;
        case kState_Paused:
            if (Button == kButton_A)
            {
                T.Since = lv_tick_get();
                T.State = kState_Running;
            }
            if (Button == kButton_Start) T.State = kState_Set;
            break;
    }
    return true;
}

static void Close(void)
{
    SetDark(false);
    if (Ui.pScreen != NULL) lv_obj_del(Ui.pScreen);
    Ui.pScreen = NULL;
}

const ExtrasApp_t Countdown_App = {
    .pName = "Timer",
    .pHint = "Goes on when you leave it, and beeps when the time is up",
    .Buttons = 1u << kButton_Start,
    .Open = Open,
    .Draw = Draw,
    .OnButton = OnButton,
    .Close = Close,
};
