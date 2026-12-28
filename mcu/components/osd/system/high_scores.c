#include "high_scores.h"

#include "audio_ui.h"
#include "osd.h"
#include "px_draw.h"

#include "nvs.h"

#include <stdio.h>

static const char *const kNvsNamespace = "cm_games";
static const char *const kNvsKeys[kNumHighScores] = { [kHighScore_Bricks] = "bricks" };

uint16_t HighScores_Get(HighScore_t Game)
{
    nvs_handle_t Handle;
    uint16_t Best = 0;
    if (nvs_open(kNvsNamespace, NVS_READONLY, &Handle) != ESP_OK) return 0;
    if (nvs_get_u16(Handle, kNvsKeys[Game], &Best) != ESP_OK) Best = 0;
    nvs_close(Handle);
    return Best;
}

static void Save(HighScore_t Game, uint16_t Best)
{
    nvs_handle_t Handle;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &Handle) != ESP_OK) return;
    (void)nvs_set_u16(Handle, kNvsKeys[Game], Best);
    (void)nvs_commit(Handle);
    nvs_close(Handle);
}

bool HighScores_Report(HighScore_t Game, uint16_t Score)
{
    if (Score <= HighScores_Get(Game)) return false;
    Save(Game, Score);
    return true;
}

// ---------------------------------------------------------------------------
// The games that keep one: a new game is a new line here (and room below).
// ---------------------------------------------------------------------------
static unsigned QuizBest(void)
{
    const AudioUIBackend_t *const pB = AudioUI_GetBackend();
    return pB != NULL && pB->QuizBest != NULL ? pB->QuizBest() : 0;
}

static void QuizErase(void)
{
    const AudioUIBackend_t *const pB = AudioUI_GetBackend();
    if (pB != NULL && pB->QuizEraseBest != NULL) pB->QuizEraseBest();
}

static unsigned BricksBest(void) { return HighScores_Get(kHighScore_Bricks); }
static void BricksErase(void) { if (HighScores_Get(kHighScore_Bricks) != 0) Save(kHighScore_Bricks, 0); }

static const struct { const char *pName; unsigned (*Get)(void); void (*Erase)(void); } kScores[] = {
    { "Song Quiz", QuizBest, QuizErase },
    { "Bricks", BricksBest, BricksErase },
};

enum {
    kX = 14, kW = kOSD_Width_px - 2 * kX, kValueW = 40,
    kTitleY = 12, kFirstY = 40, kStep = 14, kHintY = 104,
};

static struct {
    lv_obj_t *pScreen;                  // NULL: not shown
    lv_obj_t *pValues[ARRAY_SIZE(kScores)], *pHint;
    bool Any;                           // there is something to erase
    bool Asked;                         // START once: START again erases
    bool Shown;
} S;

static void Paint(lv_event_t *pEvent) { (void)pEvent; }

static lv_obj_t *Label(int X, int Y, int Width, lv_text_align_t Align, uint32_t Color, const char *pText)
{
    lv_obj_t *pLabel = lv_label_create(S.pScreen);
    lv_obj_add_style(pLabel, OSD_GetStyleTextWhite(), 0);
    lv_obj_set_style_text_font(pLabel, OSD_GetNameFont(), 0);
    lv_obj_set_style_text_color(pLabel, lv_color_hex(Color), 0);
    lv_obj_set_style_text_align(pLabel, Align, 0);
    lv_obj_set_pos(pLabel, X, Y);
    lv_obj_set_width(pLabel, Width);
    lv_label_set_text(pLabel, pText);
    return pLabel;
}

static bool Open(void)
{
    S.Asked = S.Shown = false;
    return true;
}

static void Draw(lv_obj_t *pScreen, lv_color_t Accent)
{
    if (S.pScreen == NULL)
    {
        S.pScreen = Px_Screen(pScreen, Paint);
        lv_obj_set_style_text_color(Label(kX, kTitleY, kW, LV_TEXT_ALIGN_CENTER, 0xffffff, Tr("High Scores")), Accent, 0);
        for (size_t k = 0; k < ARRAY_SIZE(kScores); ++k)
        {
            (void)Label(kX, kFirstY + (int)k * kStep, kW - kValueW, LV_TEXT_ALIGN_LEFT, 0xffffff, Tr(kScores[k].pName));
            S.pValues[k] = Label(kX + kW - kValueW, kFirstY + (int)k * kStep, kValueW, LV_TEXT_ALIGN_RIGHT, 0xffffff, "");
        }
        S.pHint = Label(kX, kHintY, kW, LV_TEXT_ALIGN_CENTER, 0x999999, "");
        S.Shown = false;
    }
    if (S.Shown) return;
    S.Shown = true;
    S.Any = false;
    for (size_t k = 0; k < ARRAY_SIZE(kScores); ++k)
    {
        const unsigned Score = kScores[k].Get();
        char Text[12];
        snprintf(Text, sizeof(Text), "%u", Score);
        if (Score > 0) S.Any = true;
        lv_label_set_text(S.pValues[k], Score > 0 ? Text : "-");
    }
    if (!S.Any) S.Asked = false;
    lv_label_set_text(S.pHint, Tr(S.Asked ? "Erase all high scores?\nSTART again: Erase\nB: Keep them" : S.Any ? "START: Erase\nB: Back" : "B: Back"));
    lv_obj_set_y(S.pHint, S.Asked ? kHintY - 12 : S.Any ? kHintY : kHintY + 12);
    lv_obj_set_style_text_color(S.pHint, lv_color_hex(S.Asked ? 0xffffff : 0x999999), 0);
}

static bool OnButton(Button_t Button)
{
    if (!S.Shown) return true;          // (what it asks isn't on the screen yet)
    S.Shown = false;
    const bool WasAsked = S.Asked;
    S.Asked = Button == kButton_Start && S.Any && !WasAsked;
    if (Button == kButton_Start && WasAsked)
        for (size_t k = 0; k < ARRAY_SIZE(kScores); ++k) kScores[k].Erase();
    return Button != kButton_B || WasAsked;
}

static void Close(void)
{
    if (S.pScreen != NULL) lv_obj_del(S.pScreen);
    S.pScreen = NULL;
}

const ExtrasApp_t HighScores_App = {
    .pName = "High Scores",
    .IsButton = true,
    .pHint = "See and erase the best scores",
    .Buttons = 1u << kButton_Start,
    .Open = Open,
    .Draw = Draw,
    .OnButton = OnButton,
    .Close = Close,
};
