#include "quiz_ui.h"

#include "audio_ui.h"
#include "lang.h"
#include "osd.h"
#include "osd_shared.h"

#include <stdio.h>
#include <string.h>

enum {
    kX = 6,
    kW = 148,
    kHeaderY = 5,
    kBarY = 18, kBarH = 3,
    kRowsY = 26, kRowStep = 15, kRowH = 12,     // the name font's lines
    kStatusY = 104,
    kStatusW = 106,
    kHintY = 121,
    kFirstChoice = kAudioUI_QuizChoices / 2,    // at most two presses to any title
    kHidden_ms = 600,                           // menu closed this long: pause

    // After the game
    kRow_Again = 3, kRow_Back,
};

static lv_obj_t *pBox;                  // all of it; NULL: not shown
static lv_obj_t *pHeader, *pCount, *pBar, *pSelection, *pText, *pStatus, *pScore, *pHint;
static lv_obj_t *pRows[kAudioUI_QuizChoices], *pValues[kRow_Again];
static size_t Selected;
static AudioUIQuizState_t Shown;        // the state Selected is for
static uint32_t ShownGeneration;
static size_t ShownSelected;
static int ShownBar;
static const AudioUIBackend_t *pB;      // while it's open
static uint32_t HiddenSince;            // menu closed since (0: open)

static lv_obj_t *Label(int X, int Y, int Width, bool NameFont)
{
    lv_obj_t *pLabel = lv_label_create(pBox);
    lv_obj_add_style(pLabel, OSD_GetStyleTextWhite(), 0);
    if (NameFont) lv_obj_set_style_text_font(pLabel, OSD_GetNameFont(), 0);
    OSD_SetScrollStyle(pLabel);
    lv_obj_set_pos(pLabel, X, Y);
    lv_obj_set_width(pLabel, Width);
    lv_label_set_text(pLabel, "");
    return pLabel;
}

static lv_obj_t *Box(lv_obj_t *pParent, int X, int Y, int Width, int Height)
{
    lv_obj_t *p = lv_obj_create(pParent);
    lv_obj_remove_style_all(p);
    lv_obj_set_pos(p, X, Y);
    lv_obj_set_size(p, Width, Height);
    lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    return p;
}

static void Create(lv_obj_t *pScreen, lv_color_t Accent)
{
    pBox = Box(pScreen, 0, 0, kOSD_Width_px, kOSD_Height_px);
    lv_obj_set_style_bg_color(pBox, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(pBox, LV_OPA_COVER, 0);
    // (Other languages' letters are taller: the name font, a bit higher.)
    const int Raise = Lang_Get() != kLang_English ? 3 : 0;
    pHeader = Label(kX, kHeaderY - Raise, 110, Raise != 0);
    lv_obj_set_style_text_color(pHeader, Accent, 0);
    pCount = Label(kX + 110, kHeaderY - Raise, kW - 110, Raise != 0);
    lv_obj_set_style_text_align(pCount, LV_TEXT_ALIGN_RIGHT, 0);
    pBar = Box(pBox, kX, kBarY, kW, kBarH);
    lv_obj_set_style_bg_color(pBar, Accent, 0);
    lv_obj_set_style_bg_opa(pBar, LV_OPA_COVER, 0);
    pSelection = Box(pBox, kX - 3, kRowsY, kW + 6, 14);
    lv_obj_set_style_border_color(pSelection, Accent, 0);
    lv_obj_set_style_border_width(pSelection, 1, 0);
    for (int k = 0; k < kAudioUI_QuizChoices; ++k)
    {
        pRows[k] = Label(kX, kRowsY + k * kRowStep, kW, true);
        lv_obj_set_height(pRows[k], kRowH);
    }
    for (int k = 0; k < kRow_Again; ++k)
    {
        pValues[k] = Label(kX + 90, kRowsY + k * kRowStep, kW - 90, true);
        lv_obj_set_style_text_align(pValues[k], LV_TEXT_ALIGN_RIGHT, 0);
    }
    pText = Label(kX, 40, kW, true);
    lv_label_set_long_mode(pText, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(pText, LV_TEXT_ALIGN_CENTER, 0);
    pStatus = Label(kX, kStatusY, kStatusW, true);
    pScore = Label(kX + kStatusW, kStatusY, kW - kStatusW, true);
    lv_obj_set_style_text_align(pScore, LV_TEXT_ALIGN_RIGHT, 0);
    pHint = Label(kX, kHintY, kW, true);
    lv_obj_set_height(pHint, kRowH);
    lv_label_set_long_mode(pHint, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_color(pHint, lv_color_hex(0x999999), 0);
    lv_label_set_text(pHeader, Tr("Song Quiz"));
    ShownSelected = SIZE_MAX;
    ShownBar = -1;
}

static void Close(void)
{
    pB->QuizStop();
    if (pBox != NULL) lv_obj_del(pBox);
    pBox = NULL;
    Shown = kAudioUI_QuizOff;
}

static bool Open(void)
{
    pB = AudioUI_GetBackend();
    if (pB == NULL || pB->QuizStart == NULL) return false;
    HiddenSince = 0;
    pB->QuizStart();
    return true;
}

static void Show(lv_obj_t *p, bool On)
{
    if (On) lv_obj_clear_flag(p, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);
}

static void SetText(lv_obj_t *pLabel, const char *pNew)
{
    if (strcmp(lv_label_get_text(pLabel), pNew) != 0) lv_label_set_text(pLabel, pNew);
}

static void SetNumber(lv_obj_t *pLabel, unsigned Number)
{
    char Digits[12];
    snprintf(Digits, sizeof(Digits), "%u", Number);
    SetText(pLabel, Digits);
}

static void SetRow(int Row, const char *pNew, uint32_t Color, bool Scroll, int Width)
{
    // (The mode first: dots change the label's own text.)
    lv_label_set_long_mode(pRows[Row], Scroll ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT);
    lv_obj_set_width(pRows[Row], Width);
    lv_obj_set_style_text_color(pRows[Row], lv_color_hex(Color), 0);
    lv_label_set_text(pRows[Row], pNew);
}

static void DrawChoices(const AudioUIQuiz_t *q)
{
    char Title[sizeof(q->Titles[0])];
    const bool Answered = q->State == kAudioUI_QuizAnswer;
    for (int k = 0; k < kAudioUI_QuizChoices; ++k)
    {
        const bool This = k == (int)Selected;
        OSD_NameText(q->Titles[k], Title, sizeof(Title), false);
        SetRow(k, Title, !Answered ? (This ? 0xffffff : 0xaaaaaa) : k == q->Right ? 0x66ff66 :
               k == q->Picked ? 0xff6666 : 0x666666, Answered ? k == q->Right : This, kW);
    }
}

static void DrawOver(const AudioUIQuiz_t *q)
{
    static const char *const kNames[] = {"Score", "Best", "Correct", "Play Again", "Back"};
    for (int k = 0; k < kAudioUI_QuizChoices; ++k)
        SetRow(k, Tr(kNames[k]), k < kRow_Again || k == (int)Selected ? 0xffffff : 0x999999, false,
               k < kRow_Again ? 90 : kW);
    SetNumber(pValues[0], q->Score);
    SetNumber(pValues[1], q->Best);
    char Text[16];
    snprintf(Text, sizeof(Text), "%u/%u", q->Correct, q->Rounds);
    SetText(pValues[2], Text);
}

// What the index is doing, or what's wrong with it.
static const char *LibraryText(const AudioUIQuiz_t *q, char *pOut, size_t Size)
{
    switch (q->Library)
    {
        case kAudioUI_BrowseReading:
            snprintf(pOut, Size, "%s\n\n%u/%u", Tr("Reading songs..."), (unsigned)q->Done, (unsigned)q->Total);
            return pOut;
        case kAudioUI_BrowseSorting:
            snprintf(pOut, Size, "%s\n\n%u/%u", Tr("Sorting songs..."), (unsigned)q->Done, (unsigned)q->Total);
            return pOut;
        case kAudioUI_BrowseEmpty:
            return Tr("No music yet\n\nPut MP3 files in a\nfolder called MUSIC\non the SD card");
        case kAudioUI_BrowseFailed:
            return q->Error == ESP_ERR_INVALID_SIZE ? Tr("The SD card is full") :
                   q->Error == ESP_ERR_NOT_FOUND ? Tr("No SD card installed") :
                   q->Error == ESP_ERR_TIMEOUT ? Tr("SD card not responding") :
                   q->Error == ESP_ERR_NO_MEM ? Tr("Not enough memory") : Tr("Could not read SD card");
        case kAudioUI_BrowseReady:
            return Tr("Get ready...");
        default:
            return Tr("Looking for new songs...");
    }
}

static bool LibraryBroken(const AudioUIQuiz_t *q)
{
    return q->State == kAudioUI_QuizLibrary && (q->Library == kAudioUI_BrowseEmpty || q->Library == kAudioUI_BrowseFailed);
}

static void Draw(lv_obj_t *pScreen, lv_color_t Accent)
{
    // Menu closed: the quiz waits (and its music stops).
    if (OSD_IsVisible()) HiddenSince = 0;
    else if (HiddenSince == 0) HiddenSince = lv_tick_get() | 1;
    else if (lv_tick_elaps(HiddenSince) >= kHidden_ms) pB->QuizPause();
    const AudioUIQuiz_t *const q = pB->QuizUpdate();
    const bool New = pBox == NULL;
    if (New) Create(pScreen, Accent);
    const bool Playing = q->State == kAudioUI_QuizPlaying, Answer = q->State == kAudioUI_QuizAnswer;
    const int Bar = Playing || Answer ? (q->TimeLeft * kW + 999) / 1000 : 0;
    if (Bar != ShownBar)
    {
        ShownBar = Bar;
        Show(pBar, Bar > 0);
        if (Bar > 0) lv_obj_set_width(pBar, Bar);
    }
    if (q->State != Shown)
    {
        if (Playing) Selected = kFirstChoice;
        if (q->State == kAudioUI_QuizOver) Selected = kRow_Again;
        Shown = q->State;
    }
    if (!New && q->Generation == ShownGeneration && Selected == ShownSelected) return;
    ShownGeneration = q->Generation;
    ShownSelected = Selected;
    lv_obj_move_foreground(pBox);       // (other menu pieces may be newer)

    const bool Over = q->State == kAudioUI_QuizOver, Rows = Playing || Answer || Over;
    for (int k = 0; k < kAudioUI_QuizChoices; ++k) Show(pRows[k], Rows);
    for (int k = 0; k < kRow_Again; ++k) Show(pValues[k], Over);
    Show(pSelection, Playing || Over);
    lv_obj_set_y(pSelection, kRowsY + (int)Selected * kRowStep);
    Show(pText, !Rows);
    const bool Scores = q->Round > 0 && !Over;
    Show(pCount, Scores);
    Show(pScore, Scores);

    char Text[200];
    snprintf(Text, sizeof(Text), "%u/%u", q->Round, q->Rounds);
    SetText(pCount, Text);
    SetNumber(pScore, q->Score);

    const char *pLine = Scores ? Tr("Score") : "";
    uint32_t Color = 0xffffff;
    const char *pHintText = Tr("B: Back");
    switch (q->State)
    {
        case kAudioUI_QuizLibrary:
            SetText(pText, LibraryText(q, Text, sizeof(Text)));
            if (LibraryBroken(q)) pHintText = Tr("A: Retry   B: Back");
            break;
        case kAudioUI_QuizTooFew:
            SetText(pText, Tr("The quiz needs at least 5 songs with different titles"));
            break;
        case kAudioUI_QuizStarting:
            SetText(pText, Tr(q->Message[0] != '\0' ? q->Message : "Get ready..."));
            pHintText = Tr("A: Pick   B: Pause");
            break;
        case kAudioUI_QuizPaused:
            snprintf(Text, sizeof(Text), "%s%s%s", Tr("Paused"), q->Message[0] != '\0' ? "\n\n" : "", Tr(q->Message));
            SetText(pText, Text);
            pHintText = Tr("A: Continue   B: Quit");
            break;
        case kAudioUI_QuizPlaying:
            DrawChoices(q);
            pHintText = Tr("A: Pick   B: Pause");
            break;
        case kAudioUI_QuizAnswer:
            DrawChoices(q);
            if (q->Points > 0) snprintf(Text, sizeof(Text), "%s +%u", Tr("Right!"), q->Points);
            else snprintf(Text, sizeof(Text), "%s", Tr(q->Picked < 0 ? "Time's up" : "Wrong"));
            pLine = Text;
            Color = q->Points > 0 ? 0x66ff66 : 0xff6666;
            break;
        case kAudioUI_QuizOver:
            DrawOver(q);
            if (q->NewBest) { pLine = Tr("New best!"); Color = 0x66ff66; }
            pHintText = "";
            break;
        case kAudioUI_QuizOff:
            break;
    }
    lv_obj_set_style_text_color(pStatus, lv_color_hex(Color), 0);
    SetText(pStatus, pLine);
    if (Answer)
    {
        OSD_NameText(q->Artist, Text, sizeof(Text), false);
        pHintText = Text;
    }
    SetText(pHint, pHintText);
}

static bool OnButton(Button_t Button)
{
    const AudioUIQuiz_t *q = pB->QuizUpdate();
    const bool Up = Button == kButton_Up, Down = Button == kButton_Down;
    // The state may have changed since it was drawn: that press was for the
    // old one.
    if (q->State != Shown) return true;
    switch (q->State)
    {
        case kAudioUI_QuizPlaying:
            if (Up || Down) Selected = (Selected + (Up ? kAudioUI_QuizChoices - 1 : 1)) % kAudioUI_QuizChoices;
            if (Button == kButton_A) pB->QuizAnswer((int)Selected);
            if (Button == kButton_B) pB->QuizPause();
            return true;
        case kAudioUI_QuizAnswer:
            if (Button == kButton_A) pB->QuizNext();
            if (Button == kButton_B) pB->QuizPause();
            return true;
        case kAudioUI_QuizStarting:
            if (Button == kButton_B) pB->QuizPause();
            return true;
        case kAudioUI_QuizPaused:
            if (Button == kButton_A) pB->QuizNext();
            return Button != kButton_B;
        case kAudioUI_QuizOver:
            if (Up || Down) Selected = Selected == kRow_Again ? kRow_Back : kRow_Again;
            if (Button == kButton_A && Selected == kRow_Again) pB->QuizStart();
            return Button != kButton_B && !(Button == kButton_A && Selected == kRow_Back);
        default:
            if (Button == kButton_A && LibraryBroken(q)) pB->QuizStart();
            return Button != kButton_B;
    }
}

const ExtrasApp_t QuizUI_App = {
    .pName = "Song Quiz",
    .pHint = "Guess the song: 10 songs, 10 seconds each. Stops the music",
    .Open = Open,
    .Draw = Draw,
    .OnButton = OnButton,
    .Close = Close,
};
