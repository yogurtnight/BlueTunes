#include "rom_browser_ui.h"
#include "pc_backup_mode.h"

#include "button.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "osd.h"
#include "tab_shared.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { kVisibleRows = 5, kRowHeight = 12, kListX = 18, kListY = 42, kMessage_ms = 2500, kClickMax_ms = 1000,
       kHintY = 101, kHintW = 80, kWideHintW = 126, kHintTurn_ms = 3000 };

typedef enum {
    kRomBrowserIdle,
    kRomBrowserSelecting,
    kRomBrowserEmpty,
    kRomBrowserLoading,
    kRomBrowserError,
    kRomBrowserModeBlocked,
    kRomBrowserBusy,            // the list isn't made yet
    kRomBrowserDetails,         // of the selected game
    kRomBrowserAsk,
} RomBrowserState_t;

typedef struct {
    lv_obj_t *pRows[kVisibleRows];
    lv_obj_t *pSelection;
    lv_obj_t *pStatus;
    lv_obj_t *pHint;
    lv_obj_t *pPosition;
    RomBrowserDataSource_t Source;
    RomBrowserState_t State;
    size_t Count;
    size_t Selected;
    bool CatalogOpen;
    esp_err_t CatalogResult;    // not ESP_OK: no list, at most "Exit Game"
    bool TrackingLoad;
    uint8_t Progress;
    bool RenderValid;
    bool RenderedBlocked;
    char CurrentName[64];
    char Error[96];
    // SELECT: GAME BOY MODE for the selected game. START: its details. They
    // aren't reported as button presses, so they're read from the held
    // buttons while drawing.
    uint8_t ClickHeld;          // the one that is down, or 0xFF
    bool ClickSpoiled;
    uint32_t ClickDownAt;
    uint8_t HintTurn;           // the hints take turns
    RomDetails_t *pDetails;
    uint32_t DetailsAt;
    const char *pMessage;       // shown in the hint line for a moment
    uint32_t MessageUntil;
    bool ForceOffered;          // a color-only game: SELECT again (while the message shows) forces it
    size_t ForceIndex;
} RomBrowserContext_t;

static RomBrowserContext_t Context = {.ClickHeld = 0xFF};
static portMUX_TYPE ContextLock = portMUX_INITIALIZER_UNLOCKED;

static uint32_t Now_ms(void)
{
    const uint32_t t = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
    return t != 0 ? t : 1;      // 0 means "not set"
}

static void CloseCatalog(void)
{
    if (Context.CatalogOpen && Context.Source.Close != NULL)
    {
        Context.Source.Close();
    }
    Context.CatalogOpen = false;
    Context.Count = 0;
    Context.Selected = 0;
}

static bool AtRoot(void)
{
    return Context.Source.AtRoot == NULL || Context.Source.AtRoot();
}

static bool IsDirectory(size_t Index)
{
    return Context.Source.IsDirectory != NULL && Context.Source.IsDirectory(Index);
}

static RomRow_t RowKind(size_t Index)
{
    if (Context.Source.RowKind != NULL) return Context.Source.RowKind(Index);
    const char *const pName = Context.Source.NameAt(Index);
    return IsDirectory(Index) ? kRomRow_Folder : pName != NULL && strcmp(pName, "Exit Game") == 0 ? kRomRow_Exit : kRomRow_Game;
}

// The first row below "Exit Game" and "Show: ...".
static size_t FirstRow(size_t Count)
{
    size_t k = 0;
    while (k < Count && (RowKind(k) == kRomRow_Exit || RowKind(k) == kRomRow_Show)) ++k;
    return k < Count ? k : 0;
}

// A game file (not a folder, not EXIT GAME) is selected.
static bool GameSelected(void)
{
    return Context.State == kRomBrowserSelecting && Context.Selected < Context.Count && RowKind(Context.Selected) == kRomRow_Game;
}

static bool GbModeOn(size_t Index)
{
    return Context.Source.GbModeAt != NULL && Context.Source.GbModeAt(Index);
}

static void ShowMessage(const char *pText)
{
    Context.ForceOffered = false;
    Context.pMessage = Tr(pText);
    Context.MessageUntil = Now_ms() + kMessage_ms;
    Context.RenderValid = false;
}

static void ToggleGbMode(void)
{
    if (!GameSelected() || Context.Source.ToggleGbMode == NULL) return;
    const bool Force = Context.ForceOffered && Context.ForceIndex == Context.Selected && Context.MessageUntil != 0;
    switch (Context.Source.ToggleGbMode(Context.Selected, Force))
    {
        case kRomGbMode_On:        ShowMessage("GB mode: On"); break;
        case kRomGbMode_Forced:    ShowMessage("GB mode: Forced"); break;
        case kRomGbMode_Off:       ShowMessage("GB mode: Off"); break;
        case kRomGbMode_ColorOnly:
            // For testers, or to see the game's own "Color only" screen.
            ShowMessage("Color only: Force?");
            Context.ForceOffered = true;
            Context.ForceIndex = Context.Selected;
            break;
        case kRomGbMode_AlreadyGb: ShowMessage("Already GB game"); break;
        default:                   ShowMessage("Couldn't change"); break;
    }
}

static void CloseDetails(void)
{
    free(Context.pDetails);
    Context.pDetails = NULL;
    if (Context.State == kRomBrowserDetails) Context.State = kRomBrowserSelecting;
    Context.RenderValid = false;
}

static void ReadDetails(void)
{
    if (Context.Source.Details(Context.Selected, Context.pDetails) != ESP_OK)
    {
        CloseDetails();
        ShowMessage("Couldn't read game");
        return;
    }
    Context.DetailsAt = Now_ms();
    Context.RenderValid = false;
}

static void ToggleDetails(void)
{
    if (Context.State == kRomBrowserDetails) { CloseDetails(); return; }
    if (!GameSelected() || Context.Source.Details == NULL) return;
    if (Context.pDetails == NULL) Context.pDetails = malloc(sizeof(RomDetails_t));
    if (Context.pDetails == NULL) return;
    Context.pMessage = NULL;
    Context.MessageUntil = 0;
    Context.State = kRomBrowserDetails;
    ReadDetails();
}

// SELECT or START clicked (pressed and let go, nothing else pressed meanwhile).
static void WatchClicks(void)
{
    if (!OSD_IsVisible())
    {
        Context.ClickHeld = 0xFF;
        return;
    }
    const uint16_t Held = Button_GetHeld() & 0xFFu;
    const uint8_t Now = (Held & (1u << kButton_Select)) != 0 ? kButton_Select : (Held & (1u << kButton_Start)) != 0 ? kButton_Start : 0xFF;
    const uint8_t Before = Context.ClickHeld;
    if (Before == 0xFF && Now != 0xFF)
    {
        Context.ClickHeld = Now;
        Context.ClickDownAt = Now_ms();
        Context.ClickSpoiled = false;
    }
    if (Context.ClickHeld != 0xFF && (Held & ~(1u << Context.ClickHeld)) != 0) Context.ClickSpoiled = true;
    if (Before == 0xFF || Held != 0) return;            // until all are let go
    Context.ClickHeld = 0xFF;
    if (Context.ClickSpoiled || Now_ms() - Context.ClickDownAt >= kClickMax_ms) return;
    if (Before == kButton_Select) ToggleGbMode();
    else ToggleDetails();
}

// What a title has in brackets at its end tells versions of a game apart, so a
// title that is too long is cut before it: "Pokémon Crystal V... (1.0)". If the
// brackets are too long as well, only what is before their first comma stays.
static void CutTitle(lv_obj_t *pLabel, char *pText, lv_coord_t Width)
{
    const lv_font_t *const pFont = lv_obj_get_style_text_font(pLabel, 0);
    const lv_coord_t Space = lv_obj_get_style_text_letter_space(pLabel, 0);
    const size_t Length = strlen(pText);
    char *const pBracket = strrchr(pText, '(');
    if (Length < 2 || pText[Length - 1] != ')' || pBracket == NULL || pBracket < pText + 2 || pBracket[-1] != ' ') return;
    if (lv_txt_get_width(pText, Length, pFont, Space, LV_TEXT_FLAG_NONE) <= Width) return;
    char End[40];
    if (snprintf(End, sizeof(End), "... %s", pBracket) >= (int)sizeof(End) || lv_txt_get_width(End, strlen(End), pFont, Space, LV_TEXT_FLAG_NONE) > Width * 5 / 8)
    {
        const char *const pComma = strchr(pBracket, ',');
        if (pComma == NULL || snprintf(End, sizeof(End), "... %.*s)", (int)(pComma - pBracket), pBracket) >= (int)sizeof(End)) return;
        if (lv_txt_get_width(End, strlen(End), pFont, Space, LV_TEXT_FLAG_NONE) > Width * 5 / 8) return;
    }
    const lv_coord_t Room = Width - 1 - lv_txt_get_width(End, strlen(End), pFont, Space, LV_TEXT_FLAG_NONE);
    size_t Cut = (size_t)(pBracket - pText);
    while (Cut > 0 && (pText[Cut - 1] == ' ' || ((uint8_t)pText[Cut] & 0xC0) == 0x80 || lv_txt_get_width(pText, Cut, pFont, Space, LV_TEXT_FLAG_NONE) > Room)) --Cut;
    if (Cut + strlen(End) <= Length) strcpy(pText + Cut, End);
}

static void MakeDisplayName(const char *pName, RomRow_t Kind, char *pOutput, size_t OutSize)
{
    // Names keep their own characters (accents, kana,
    // kanji, Hangul...) and are shown in the name font.
    char Raw[256];
    snprintf(Raw, sizeof(Raw), "%s", pName != NULL ? pName : "");
    switch (Kind)
    {
        case kRomRow_Exit:
        case kRomRow_Choice:
        case kRomRow_Chosen:
            snprintf(pOutput, OutSize, "%s", Tr(Raw));
            break;
        case kRomRow_Show:
            snprintf(pOutput, OutSize, Tr("Show: %s"), Tr(Raw));
            break;
        case kRomRow_Folder:
        {
            char Clean[160];
            OSD_NameText(Raw, Clean, sizeof(Clean), true);
            snprintf(pOutput, OutSize, "[%s]", Clean);
            break;
        }
        default:
            OSD_NameText(Raw, pOutput, OutSize, Kind == kRomRow_Game);
            break;
    }
}

static const size_t kFirst = SIZE_MAX;   // a selection: the first game

// What there is to say or ask once the list is there.
static void AfterOpening(void)
{
    const char *const p = Context.Source.Message != NULL ? Context.Source.Message() : NULL;
    if (p != NULL) ShowMessage(p);
    if (Context.State == kRomBrowserSelecting && Context.Source.Question != NULL && Context.Source.Question() != NULL)
        Context.State = kRomBrowserAsk;
}

static void SetCatalogResult(esp_err_t Result, size_t Count, size_t Selected)
{
    Context.RenderValid = false;
    Context.CatalogOpen = true;
    if (Result == ESP_ERR_NOT_FINISHED)
    {
        Context.CatalogResult = ESP_OK;
        Context.Count = 0;
        Context.Selected = kFirst;
        Context.State = kRomBrowserBusy;
        return;
    }
    Context.CatalogResult = Result;
    if (Result != ESP_OK && Count > 0) Count = RowKind(0) == kRomRow_Exit ? 1 : 0;
    Context.Count = Count;
    Context.Selected = Selected < Context.Count ? Selected : FirstRow(Count);
    if (Result != ESP_OK)
    {
        snprintf(Context.Error, sizeof(Context.Error), "%s",
                 Result == ESP_ERR_NOT_FOUND ? Tr("No SD card installed") :
                 Result == ESP_ERR_TIMEOUT ? Tr("SD card not responding") :
                 Tr("Could not read SD card"));
        Context.State = Count == 0 ? kRomBrowserError : kRomBrowserSelecting;
        return;
    }
    Context.State = Count == 0 ? kRomBrowserEmpty : kRomBrowserSelecting;
}

static void OpenCatalog(void)
{
    Context.RenderValid = false;
    if (Context.Source.Open == NULL || Context.Source.NameAt == NULL ||
        Context.Source.Close == NULL || Context.Source.Start == NULL)
    {
        snprintf(Context.Error, sizeof(Context.Error), "%s", Tr("Not ready"));
        Context.State = kRomBrowserError;
        return;
    }
    size_t Count = 0;
    const esp_err_t Result = Context.Source.Open(&Count);
    // Read again after a game started (see SetComplete): keep the cursor.
    // For the first time: on "Exit Game" while a game runs.
    size_t Selected = Context.Selected;
    if (Selected == 0 && Result == ESP_OK && Count > 0 && RowKind(0) == kRomRow_Show) Selected = kFirst;
    SetCatalogResult(Result, Count, Selected);
    AfterOpening();
}

// "Exit Game" appears or goes while the list is up: the cursor stays on the
// same game.
static void UpdateRows(void)
{
    if (Context.Source.UpdateRows == NULL ||
        (Context.State != kRomBrowserSelecting && Context.State != kRomBrowserEmpty &&
         !(Context.State == kRomBrowserError && Context.CatalogResult != ESP_OK && !Context.TrackingLoad))) return;
    size_t Count = 0, Selected = Context.Selected;
    if (!Context.Source.UpdateRows(&Count, &Selected)) return;
    Context.ForceOffered = false;
    SetCatalogResult(Context.CatalogResult, Count, Selected);
}

void RomBrowserUI_RegisterDataSource(const RomBrowserDataSource_t *pSource)
{
    if (pSource != NULL) Context.Source = *pSource;
}

void RomBrowserUI_SetProgress(uint32_t Completed, uint32_t Total)
{
    portENTER_CRITICAL(&ContextLock);
    if (Context.TrackingLoad && Context.State == kRomBrowserLoading && Total != 0)
    {
        const uint32_t Bounded = Completed < Total ? Completed : Total;
        const uint8_t Progress = (uint8_t)((Bounded * 100u) / Total);
        if (Progress != Context.Progress)
        {
            Context.Progress = Progress;
            Context.RenderValid = false;
        }
    }
    portEXIT_CRITICAL(&ContextLock);
}

bool RomBrowserUI_SetComplete(void)
{
    portENTER_CRITICAL(&ContextLock);
    const bool CloseMenu = Context.TrackingLoad;
    if (CloseMenu)
    {
        Context.TrackingLoad = false;
        // Read the list again the next time it is shown: a game started or
        // stopped adds or removes the STOP CURRENT GAME entry.
        Context.State = kRomBrowserIdle;
        Context.Progress = 0;
        Context.RenderValid = false;
    }
    portEXIT_CRITICAL(&ContextLock);
    return CloseMenu;
}

void RomBrowserUI_SetError(esp_err_t Error)
{
    portENTER_CRITICAL(&ContextLock);
    if (Context.TrackingLoad)
    {
        snprintf(Context.Error, sizeof(Context.Error), Tr("Could not load\n%s"), esp_err_to_name(Error));
        Context.State = kRomBrowserError;
        Context.RenderValid = false;
    }
    portEXIT_CRITICAL(&ContextLock);
}

static lv_obj_t *Label(lv_obj_t *pScreen, int X, int Y, int Width)
{
    lv_obj_t *pLabel = lv_label_create(pScreen);
    lv_obj_add_style(pLabel, OSD_GetStyleTextWhite(), 0);
    OSD_SetScrollStyle(pLabel);         // wait, scroll gently, pause, repeat
    lv_obj_set_pos(pLabel, X, Y);
    lv_obj_set_width(pLabel, Width);
    return pLabel;
}

// What each row shows now. Setting a text or a color again starts its scrolling
// over (the hint below the list changes every few seconds), and a long title
// would never get to its end: a row that hasn't changed isn't touched.
static uint32_t Drawn[kVisibleRows];        // 0: nothing
static bool IsDrawn(int Row, const char *pText, bool Font, uint32_t Look)
{
    uint32_t h = 2166136261u ^ Look ^ (Font ? (uint32_t)(uintptr_t)OSD_GetNameFont() : 1u);
    while (*pText != '\0') h = (h ^ (uint8_t)*pText++) * 16777619u;
    if (h == 0) h = 1;
    if (Drawn[Row] == h) return true;
    Drawn[Row] = h;
    return false;
}
static void HideRow(int Row)
{
    Drawn[Row] = 0;
    lv_obj_add_flag(Context.pRows[Row], LV_OBJ_FLAG_HIDDEN);
}

// A row's text in the name font (3 px higher, taller box: accents,
// descenders) or in the menu's.
static void SetRowFont(lv_obj_t *pLabel, int Row, bool NameFont)
{
    const int RowY = kListY + Row * kRowHeight;
    if (NameFont) lv_obj_set_style_text_font(pLabel, OSD_GetNameFont(), 0);
    else lv_obj_remove_local_style_prop(pLabel, LV_STYLE_TEXT_FONT, 0);
    lv_obj_set_pos(pLabel, kListX, NameFont ? RowY - 3 : RowY);
    lv_obj_set_height(pLabel, NameFont ? kRowHeight : kRowHeight - 2);
}

static void Join(char *pOut, size_t Size, const char *pText)
{
    const size_t n = strlen(pOut);
    if (pText[0] != '\0' && n < Size) snprintf(pOut + n, Size - n, "%s%s", n > 0 ? "  " : "", pText);
}

// Title / maker / year, genre, players / language, region, version, kind /
// which kind it is listed as.
static void DrawDetails(lv_color_t Accent)
{
    const RomDetails_t *const d = Context.pDetails;
    char Text[kVisibleRows][160];
    memset(Text, 0, sizeof(Text));
    if (d->Title[0] != '\0') OSD_NameText(d->Title, Text[0], sizeof(Text[0]), false);
    else MakeDisplayName(Context.Source.NameAt(Context.Selected), kRomRow_Game, Text[0], sizeof(Text[0]));
    char Maker[100];
    const bool Both = d->Developer[0] != '\0' && d->Publisher[0] != '\0' && strcmp(d->Developer, d->Publisher) != 0;
    snprintf(Maker, sizeof(Maker), "%s%s%s", d->Developer[0] != '\0' ? d->Developer : d->Publisher, Both ? " / " : "", Both ? d->Publisher : "");
    OSD_NameText(Maker, Text[1], sizeof(Text[1]), false);
    char Number[40] = "";
    if (d->Year != 0) snprintf(Number, sizeof(Number), "%u", d->Year);
    Join(Text[2], sizeof(Text[2]), Number);
    if (d->pGenre[0] != '\0') Join(Text[2], sizeof(Text[2]), Tr(d->pGenre));
    if (Text[1][0] == '\0' && Text[2][0] == '\0')
        snprintf(Text[1], sizeof(Text[1]), "%s", Tr(d->Pending ? "Reading game..." : d->Title[0] == '\0' ? "Not in the database" : ""));
    if (d->Players == 1) Join(Text[2], sizeof(Text[2]), Tr("1 player"));
    else if (d->Players > 1)
    {
        snprintf(Number, sizeof(Number), Tr("%u players"), d->Players);
        Join(Text[2], sizeof(Text[2]), Number);
    }
    Join(Text[3], sizeof(Text[3]), d->Pending && Text[1][0] != '\0' && strcmp(Text[1], Tr("Reading game...")) != 0 ? Tr("Reading game...") : d->Release);
    if (d->pKind[0] != '\0') Join(Text[3], sizeof(Text[3]), Tr(d->pKind));
    if (d->Chromatic) Join(Text[3], sizeof(Text[3]), "Chromatic");
    if (d->pListedAs[0] != '\0') snprintf(Text[4], sizeof(Text[4]), Tr("Listed as: %s"), Tr(d->pListedAs));
    for (int Row = 0; Row < kVisibleRows; ++Row)
    {
        lv_obj_t *const pLabel = Context.pRows[Row];
        const uint32_t Color = Row == 0 || (Row == 4 && d->CanSwitch) ? 0xffffff : 0xbbbbbb;
        if (IsDrawn(Row, Text[Row], true, Color)) continue;
        SetRowFont(pLabel, Row, true);
        lv_obj_set_style_bg_opa(pLabel, LV_OPA_TRANSP, 0);
        lv_obj_set_style_text_align(pLabel, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_style_text_color(pLabel, lv_color_hex(Color), 0);
        lv_label_set_long_mode(pLabel, LV_LABEL_LONG_SCROLL_CIRCULAR);
        lv_label_set_text(pLabel, Text[Row]);
        lv_obj_clear_flag(pLabel, LV_OBJ_FLAG_HIDDEN);
    }
    if (d->CanSwitch)
    {
        lv_obj_set_style_border_color(Context.pSelection, Accent, 0);
        lv_obj_set_pos(Context.pSelection, kListX - 3, kListY + 4 * kRowHeight - 3);
        lv_obj_clear_flag(Context.pSelection, LV_OBJ_FLAG_HIDDEN);
    }
    else lv_obj_add_flag(Context.pSelection, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(Context.pStatus, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_width(Context.pHint, kWideHintW);
    lv_label_set_text(Context.pHint, Context.pMessage != NULL ? Context.pMessage : Tr(d->CanSwitch ? "A: Change  B: Back" : "B: Back"));
    lv_label_set_text_static(Context.pPosition, "");
}

// The line below the list: what the buttons do, in turns.
static const char *ListHint(char *pBuffer, size_t Size)
{
    if (GameSelected())
    {
        const bool Gb = Context.Source.ToggleGbMode != NULL, Info = Context.Source.Details != NULL;
        return Gb && (!Info || Context.HintTurn == 0) ? Tr("SELECT: GB mode") : Info ? Tr("START: Info") : "";
    }
    uint32_t Done, Total;
    if (Context.Selected < Context.Count && Context.Source.Reading != NULL && Context.Source.Reading(&Done, &Total))
    {
        snprintf(pBuffer, Size, Tr("Reading %u/%u"), (unsigned)Done, (unsigned)Total);
        return pBuffer;
    }
    return "";
}

OSD_Result_t RomBrowserUI_Draw(void *pArg)
{
    if (pArg == NULL || ((Tab_DrawCtx_t *)pArg)->pScreen == NULL)
    {
        return kOSD_Result_Err_NullDataPtr;
    }
    const Tab_DrawCtx_t *pDraw = pArg;
    lv_obj_t *pScreen = pDraw->pScreen;
    const bool Blocked = PCBackupMode_GetState() == kPCBackupModeState_On;
    if (!Blocked && Context.State == kRomBrowserIdle) OpenCatalog();
    if (!Blocked && Context.State == kRomBrowserBusy)
    {
        char Text[sizeof(Context.Error)];
        if (!Context.Source.Busy(Text, sizeof(Text))) OpenCatalog();
        else if (strcmp(Text, Context.Error) != 0)
        {
            memcpy(Context.Error, Text, sizeof(Text));
            Context.RenderValid = false;
        }
    }
    if (Context.State == kRomBrowserDetails && Context.pDetails->Pending && Now_ms() - Context.DetailsAt >= 500) ReadDetails();
    UpdateRows();

    if (Context.pStatus == NULL)
    {
        Context.pStatus = Label(pScreen, kListX, kListY, 126);
        lv_label_set_long_mode(Context.pStatus, LV_LABEL_LONG_WRAP);
        Context.pHint = Label(pScreen, kListX + 2, kHintY, kHintW);
        Context.pPosition = Label(pScreen, 101, kHintY, 43);
        lv_obj_set_style_text_align(Context.pPosition, LV_TEXT_ALIGN_RIGHT, 0);
        Context.pSelection = lv_obj_create(pScreen);
        lv_obj_remove_style_all(Context.pSelection);
        lv_obj_set_size(Context.pSelection, 130, 13);
        lv_obj_set_style_border_color(Context.pSelection, pDraw->AccentColor, 0);
        lv_obj_set_style_border_width(Context.pSelection, 1, 0);
        for (size_t Row = 0; Row < kVisibleRows; ++Row)
        {
            Context.pRows[Row] = Label(pScreen, kListX, kListY + Row * kRowHeight, 126);
            Drawn[Row] = 0;
            lv_obj_set_height(Context.pRows[Row], kRowHeight - 2);
            lv_label_set_long_mode(Context.pRows[Row], LV_LABEL_LONG_DOT);
        }
        Context.RenderValid = false;
    }

    WatchClicks();
    const uint8_t Turn = (uint8_t)(Now_ms() / kHintTurn_ms % 2);
    if (Turn != Context.HintTurn)
    {
        Context.HintTurn = Turn;
        if (Context.State == kRomBrowserSelecting && Context.Source.Details != NULL) Context.RenderValid = false;
    }
    if (Context.MessageUntil != 0 && (int32_t)(Now_ms() - Context.MessageUntil) >= 0)
    {
        Context.MessageUntil = 0;
        Context.pMessage = NULL;
        Context.ForceOffered = false;
        Context.RenderValid = false;
    }

    portENTER_CRITICAL(&ContextLock);
    const RomBrowserState_t State = Blocked ? kRomBrowserModeBlocked : Context.State;
    const uint8_t Progress = Context.Progress;
    const bool Dirty = !Context.RenderValid || Context.RenderedBlocked != Blocked;
    Context.RenderValid = true;
    Context.RenderedBlocked = Blocked;
    char Name[64], Error[96];
    memcpy(Name, Context.CurrentName, sizeof(Name));
    memcpy(Error, Context.Error, sizeof(Error));
    portEXIT_CRITICAL(&ContextLock);
    if (!Dirty) return kOSD_Result_Ok;

    if (State == kRomBrowserDetails)
    {
        DrawDetails(pDraw->AccentColor);
        return kOSD_Result_Ok;
    }
    const bool Selecting = State == kRomBrowserSelecting;
    const bool OnlyExit = Selecting && Context.CatalogResult != ESP_OK;
    lv_obj_set_y(Context.pStatus, OnlyExit ? kListY + kRowHeight + 8 : kListY);
    if (Selecting)
    {
        if (OnlyExit)
        {
            lv_label_set_text(Context.pStatus, Error);
            lv_obj_clear_flag(Context.pStatus, LV_OBJ_FLAG_HIDDEN);
        }
        else lv_obj_add_flag(Context.pStatus, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(Context.pSelection, LV_OBJ_FLAG_HIDDEN);
        const size_t First = Context.Selected < kVisibleRows
            ? 0 : Context.Selected - kVisibleRows + 1;
        for (size_t Row = 0; Row < kVisibleRows; ++Row)
        {
            lv_obj_t *pLabel = Context.pRows[Row];
            const size_t Index = First + Row;
            if (Index >= Context.Count)
            {
                HideRow((int)Row);
                continue;
            }
            char DisplayName[192];
            const char *pRaw = Context.Source.NameAt(Index);
            const RomRow_t Kind = RowKind(Index);
            // "Exit Game" and "Show: ..." are solid buttons, so they can't be
            // taken for games.
            const bool Solid = Kind == kRomRow_Exit || Kind == kRomRow_Show;
            const bool IsText = Solid || Kind == kRomRow_Choice || Kind == kRomRow_Chosen;
            MakeDisplayName(pRaw, Kind, DisplayName, sizeof(DisplayName));
            if (Kind == kRomRow_Game && GbModeOn(Index))
            {
                // Marked, in front: long titles are cut off.
                char Marked[sizeof(DisplayName)];
                snprintf(Marked, sizeof(Marked), "(GB) %.180s", DisplayName);
                strcpy(DisplayName, Marked);
            }
            const int RowY = kListY + (int)Row * kRowHeight;
            const bool Selected = Index == Context.Selected, NameFont = !IsText || Lang_Get() != kLang_English;
            if (!IsDrawn((int)Row, DisplayName, NameFont, 0x1000000u + (uint32_t)Kind * 4 + (Selected ? 2 : 0)))
            {
                const uint32_t Dark = Kind == kRomRow_Show ? 0x1f5c2e : 0x99205c, Bright = Kind == kRomRow_Show ? 0x2f8a45 : 0xff3399;
                SetRowFont(pLabel, (int)Row, NameFont);
                lv_obj_clear_flag(pLabel, LV_OBJ_FLAG_HIDDEN);
                lv_obj_set_style_bg_color(pLabel, lv_color_hex(Selected ? Bright : Dark), 0);
                lv_obj_set_style_bg_opa(pLabel, Solid ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
                lv_obj_set_style_text_align(pLabel, Solid ? LV_TEXT_ALIGN_CENTER : LV_TEXT_ALIGN_LEFT, 0);
                lv_obj_set_style_text_color(pLabel, Kind == kRomRow_Chosen ? pDraw->AccentColor : lv_color_hex(Selected || Solid ? 0xffffff : 0x999999), 0);
                if (Kind == kRomRow_Game && !Selected) CutTitle(pLabel, DisplayName, 126);
                lv_label_set_long_mode(pLabel, Selected ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT);
                lv_label_set_text(pLabel, DisplayName);
            }
            if (Selected)
            {
                lv_obj_set_style_border_color(Context.pSelection, Solid ? lv_color_white() : pDraw->AccentColor, 0);
                lv_obj_set_pos(Context.pSelection, kListX - 3, RowY - 3);
            }
        }
        // Only the rows above the list: say that nothing is in it.
        if (!OnlyExit && Context.Count > 0 && RowKind(Context.Count - 1) == kRomRow_Show)
        {
            lv_obj_set_y(Context.pStatus, kListY + (int)Context.Count * kRowHeight + 8);
            lv_label_set_text_static(Context.pStatus, Tr("No games here"));
            lv_obj_clear_flag(Context.pStatus, LV_OBJ_FLAG_HIDDEN);
        }
        char Hint[64];
        lv_label_set_text(Context.pHint,
            Context.pMessage != NULL ? Context.pMessage
            : OnlyExit ? Tr("B: Refresh") : ListHint(Hint, sizeof(Hint)));
        // A message gets the whole line (the position comes back after it).
        lv_obj_set_width(Context.pHint, Context.pMessage != NULL ? kWideHintW : kHintW);
        if (Context.pMessage != NULL || OnlyExit) lv_label_set_text_static(Context.pPosition, "");
        else lv_label_set_text_fmt(Context.pPosition, "%u/%u", (unsigned)(Context.Selected + 1), (unsigned)Context.Count);
    }
    else
    {
        for (size_t Row = 0; Row < kVisibleRows; ++Row)
            HideRow((int)Row);
        lv_obj_add_flag(Context.pSelection, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(Context.pStatus, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text_static(Context.pPosition, "");
        lv_label_set_text_static(Context.pHint,
            State == kRomBrowserLoading || State == kRomBrowserBusy || Blocked ? "" :
            State == kRomBrowserAsk ? Tr("A: Yes  B: No") : Tr("A: Refresh"));
        switch (State)
        {
            case kRomBrowserEmpty:
                lv_label_set_text_static(Context.pStatus,
                    AtRoot() ? Tr("No backups\non SD card") : Tr("Empty folder"));
                break;
            case kRomBrowserLoading:
                lv_label_set_text_fmt(Context.pStatus, Tr("Loading\n%s\n%u%%"), Name, (unsigned)Progress);
                break;
            case kRomBrowserError:
            case kRomBrowserBusy:
                lv_label_set_text(Context.pStatus, Error);
                break;
            case kRomBrowserAsk:
                lv_label_set_text_static(Context.pStatus, Tr(Context.Source.Question()));
                break;
            case kRomBrowserModeBlocked:
                lv_label_set_text_static(Context.pStatus,
                                        Tr("Disable C. Magician\nin system settings"));
                break;
            default:
                break;
        }
    }
    return kOSD_Result_Ok;
}

OSD_Result_t RomBrowserUI_OnButton(Button_t Button, ButtonState_t State, void *pArg)
{
    (void)pArg;
    if (State != kButtonState_Pressed) return kOSD_Result_Ok;
    if (PCBackupMode_GetState() == kPCBackupModeState_On) return kOSD_Result_Ok;
    if (Context.State == kRomBrowserBusy) return kOSD_Result_Ok;
    if (Context.State == kRomBrowserDetails)
    {
        if (Button == kButton_B) CloseDetails();
        else if (Button == kButton_A && Context.pDetails->CanSwitch)
        {
            if (Context.Source.SwitchType(Context.Selected) == ESP_OK) ReadDetails();
            else ShowMessage("Couldn't change");
        }
        return kOSD_Result_Ok;
    }
    if (Context.State == kRomBrowserAsk)
    {
        if (Button != kButton_A && Button != kButton_B) return kOSD_Result_Ok;
        Context.State = kRomBrowserSelecting;
        Context.RenderValid = false;
        Context.Source.Answer(Button == kButton_A);
        if (Button == kButton_A) SetCatalogResult(ESP_ERR_NOT_FINISHED, 0, kFirst);
        return kOSD_Result_Ok;
    }
    if (Button == kButton_B && Context.State != kRomBrowserLoading)
    {
        Context.TrackingLoad = false;
        if (!AtRoot() && Context.Source.Parent != NULL)
        {
            size_t Count = 0, Selected = kFirst;
            const esp_err_t Result = Context.Source.Parent(&Count, &Selected);
            SetCatalogResult(Result, Count, Selected);
            AfterOpening();
        }
        else if (Context.State == kRomBrowserError || Context.CatalogResult != ESP_OK) OpenCatalog();
        return kOSD_Result_Ok;
    }
    if (Context.State == kRomBrowserSelecting)
    {
        if (Button == kButton_Up || Button == kButton_Down)
        {
            Context.Selected = Button == kButton_Up
                ? (Context.Selected == 0 ? Context.Count - 1 : Context.Selected - 1)
                : (Context.Selected + 1) % Context.Count;
            Context.RenderValid = false;
        }
        else if (Button == kButton_Left || Button == kButton_Right)
        {
            if (Context.Source.Jump != NULL) Context.Selected = Context.Source.Jump(Context.Selected, Button == kButton_Right);
            Context.RenderValid = false;
        }
        else if (Button == kButton_A)
        {
            if (IsDirectory(Context.Selected) && Context.Source.Enter != NULL)
            {
                size_t Count = 0, Selected = kFirst;
                const esp_err_t Result = Context.Source.Enter(Context.Selected, &Count, &Selected);
                SetCatalogResult(Result, Count, Selected);
                AfterOpening();
                return kOSD_Result_Ok;
            }
            const char *pName = Context.Source.NameAt(Context.Selected);
            {
                OSD_NameText(pName != NULL ? pName : "", Context.CurrentName, sizeof(Context.CurrentName), true);
            }
            portENTER_CRITICAL(&ContextLock);
            Context.TrackingLoad = true;
            Context.State = kRomBrowserLoading;
            Context.Progress = 0;
            Context.RenderValid = false;
            portEXIT_CRITICAL(&ContextLock);
            const esp_err_t Result = Context.Source.Start(Context.Selected);
            if (Result != ESP_OK) RomBrowserUI_SetError(Result);
        }
    }
    else if (Context.State != kRomBrowserLoading && Button == kButton_A)
    {
        Context.TrackingLoad = false;
        OpenCatalog();
    }
    return kOSD_Result_Ok;
}

uint16_t RomBrowserUI_ClaimedButtons(void)
{
    // Left and Right leave the tab, except in the long lists.
    return Context.State == kRomBrowserSelecting && Context.Source.CanJump != NULL && Context.Source.CanJump()
        ? (uint16_t)((1u << kButton_Left) | (1u << kButton_Right)) : 0;
}

OSD_Result_t RomBrowserUI_OnTransition(void *pArg)
{
    (void)pArg;
    CloseDetails();
    portENTER_CRITICAL(&ContextLock);
    Context.TrackingLoad = false;
    Context.State = kRomBrowserIdle;
    Context.RenderValid = false;
    portEXIT_CRITICAL(&ContextLock);
    CloseCatalog();
    lv_obj_t **Objects[] = {&Context.pStatus, &Context.pHint, &Context.pPosition, &Context.pSelection};
    for (size_t Index = 0; Index < ARRAY_SIZE(Objects); ++Index)
    {
        if (*Objects[Index] != NULL) lv_obj_del(*Objects[Index]);
        *Objects[Index] = NULL;
    }
    for (size_t Row = 0; Row < kVisibleRows; ++Row)
    {
        if (Context.pRows[Row] != NULL) lv_obj_del(Context.pRows[Row]);
        Context.pRows[Row] = NULL;
    }
    return kOSD_Result_Ok;
}
