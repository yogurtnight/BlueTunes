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
#include <string.h>

enum { kVisibleRows = 5, kRowHeight = 12, kListX = 18, kListY = 42, kMessage_ms = 2500, kClickMax_ms = 1000,
       kHintY = 101, kHintW = 80, kWideHintW = 126 };

typedef enum {
    kRomBrowserIdle,
    kRomBrowserSelecting,
    kRomBrowserEmpty,
    kRomBrowserLoading,
    kRomBrowserError,
    kRomBrowserModeBlocked,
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
    // SELECT: GAME BOY MODE for the selected game. SELECT isn't reported as
    // a button press, so it's read from the held buttons while drawing.
    bool SelectWasHeld;
    bool SelectSpoiled;
    uint32_t SelectDownAt;
    const char *pMessage;       // shown in the hint line for a moment
    uint32_t MessageUntil;
    bool ForceOffered;          // a color-only game: SELECT again (while the message shows) forces it
    size_t ForceIndex;
} RomBrowserContext_t;

static RomBrowserContext_t Context;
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

// Rows the browser adds itself (not file names).
static bool IsMenuRow(const char *pName, bool Directory)
{
    return !Directory && pName != NULL && strcmp(pName, "Exit Game") == 0;
}

// A game file (not a folder, not EXIT GAME) is selected.
static bool GameSelected(void)
{
    if (Context.State != kRomBrowserSelecting || Context.Selected >= Context.Count) return false;
    const bool Directory = IsDirectory(Context.Selected);
    return !Directory && !IsMenuRow(Context.Source.NameAt(Context.Selected), Directory);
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

// SELECT clicked (pressed and let go, nothing else pressed meanwhile).
static void WatchSelect(void)
{
    if (!OSD_IsVisible())
    {
        Context.SelectWasHeld = false;
        return;
    }
    const uint16_t Held = Button_GetHeld();
    const bool Select = (Held & (1u << kButton_Select)) != 0;
    if (Select && !Context.SelectWasHeld)
    {
        Context.SelectDownAt = Now_ms();
        Context.SelectSpoiled = false;
    }
    if ((Held & ~(1u << kButton_Select) & 0xFFu) != 0) Context.SelectSpoiled = true;
    if (!Select && Context.SelectWasHeld && !Context.SelectSpoiled &&
        Now_ms() - Context.SelectDownAt < kClickMax_ms)
        ToggleGbMode();
    Context.SelectWasHeld = Select;
}

static void MakeDisplayName(const char *pName, bool Directory, char *pOutput, size_t OutSize)
{
    // Drop the extension. Names keep their own characters (accents, kana,
    // kanji, Hangul...) and are shown in the name font.
    char Raw[256];
    snprintf(Raw, sizeof(Raw), "%s", pName != NULL ? pName : "");
    if (!Directory)
    {
        char *pDot = strrchr(Raw, '.');
        if (pDot != NULL) *pDot = '\0';
    }
    if (IsMenuRow(pName, Directory))
    {
        snprintf(pOutput, OutSize, "%s", Tr(Raw));
    }
    else if (Directory)
    {
        char Clean[160];
        OSD_NameText(Raw, Clean, sizeof(Clean), true);
        snprintf(pOutput, OutSize, "[%s]", Clean);
    }
    else
    {
        OSD_NameText(Raw, pOutput, OutSize, true);
    }
}

static void SetCatalogResult(esp_err_t Result, size_t Count, size_t Selected)
{
    Context.RenderValid = false;
    Context.CatalogOpen = true;
    Context.CatalogResult = Result;
    if (Result != ESP_OK && Count > 0) Count = IsMenuRow(Context.Source.NameAt(0), false) ? 1 : 0;
    Context.Count = Count;
    Context.Selected = Selected < Context.Count ? Selected : 0;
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
    SetCatalogResult(Result, Count, Context.Selected);
}

// "Exit Game" appears or goes while the list is up: the cursor stays on the
// same game.
static void UpdateRows(void)
{
    if (Context.Source.UpdateRows == NULL ||
        (Context.State != kRomBrowserSelecting && Context.State != kRomBrowserEmpty &&
         !(Context.State == kRomBrowserError && Context.CatalogResult != ESP_OK && !Context.TrackingLoad))) return;
    const size_t Before = Context.Count;
    size_t Count = 0;
    if (!Context.Source.UpdateRows(&Count)) return;
    size_t Selected = Context.Selected;
    if (Count > Before && Before > 0) ++Selected;
    else if (Count < Before && Selected > 0) --Selected;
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
            lv_obj_set_height(Context.pRows[Row], kRowHeight - 2);
            lv_label_set_long_mode(Context.pRows[Row], LV_LABEL_LONG_DOT);
        }
        Context.RenderValid = false;
    }

    WatchSelect();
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
                lv_obj_add_flag(pLabel, LV_OBJ_FLAG_HIDDEN);
                continue;
            }
            char DisplayName[192];
            const char *pRaw = Context.Source.NameAt(Index);
            const bool Directory = IsDirectory(Index);
            const bool IsName = !IsMenuRow(pRaw, Directory);
            MakeDisplayName(pRaw, Directory, DisplayName, sizeof(DisplayName));
            if (IsName && !Directory && GbModeOn(Index))
            {
                // Marked.
                const size_t n = strlen(DisplayName);
                snprintf(DisplayName + n, sizeof(DisplayName) - n, " (GB)");
            }
            const int RowY = kListY + (int)Row * kRowHeight;
            if (IsName || Lang_Get() != kLang_English)
            {
                // Name font: 3 px higher, taller box (accents, descenders).
                lv_obj_set_style_text_font(pLabel, OSD_GetNameFont(), 0);
                lv_obj_set_pos(pLabel, kListX, RowY - 3);
                lv_obj_set_height(pLabel, kRowHeight);
            }
            else
            {
                lv_obj_remove_local_style_prop(pLabel, LV_STYLE_TEXT_FONT, 0);
                lv_obj_set_pos(pLabel, kListX, RowY);
                lv_obj_set_height(pLabel, kRowHeight - 2);
            }
            lv_obj_clear_flag(pLabel, LV_OBJ_FLAG_HIDDEN);
            const bool Selected = Index == Context.Selected;
            // EXIT GAME is a solid button, so it can't be taken for a game.
            lv_obj_set_style_bg_color(pLabel, lv_color_hex(Selected ? 0xff3399 : 0x99205c), 0);
            lv_obj_set_style_bg_opa(pLabel, IsName ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
            lv_obj_set_style_text_align(pLabel, IsName ? LV_TEXT_ALIGN_LEFT : LV_TEXT_ALIGN_CENTER, 0);
            lv_label_set_long_mode(pLabel, Selected ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT);
            lv_obj_set_style_text_color(pLabel, lv_color_hex(Selected || !IsName ? 0xffffff : 0x999999), 0);
            lv_label_set_text(pLabel, DisplayName);
            if (Selected)
            {
                lv_obj_set_style_border_color(Context.pSelection, IsName ? pDraw->AccentColor : lv_color_white(), 0);
                lv_obj_set_pos(Context.pSelection, kListX - 3, RowY - 3);
            }
        }
        lv_label_set_text_static(Context.pHint,
            Context.pMessage != NULL ? Context.pMessage
            : OnlyExit ? Tr("B: Refresh")
            : GameSelected() && Context.Source.ToggleGbMode != NULL ? Tr("SELECT: GB mode") : "");
        // A message gets the whole line (the position comes back after it).
        lv_obj_set_width(Context.pHint, Context.pMessage != NULL ? kWideHintW : kHintW);
        if (Context.pMessage != NULL || OnlyExit) lv_label_set_text_static(Context.pPosition, "");
        else lv_label_set_text_fmt(Context.pPosition, "%u/%u", (unsigned)(Context.Selected + 1), (unsigned)Context.Count);
    }
    else
    {
        for (size_t Row = 0; Row < kVisibleRows; ++Row)
            lv_obj_add_flag(Context.pRows[Row], LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(Context.pSelection, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(Context.pStatus, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text_static(Context.pPosition, "");
        lv_label_set_text_static(Context.pHint,
            State == kRomBrowserLoading || Blocked ? "" : Tr("A: Refresh"));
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
                lv_label_set_text(Context.pStatus, Error);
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
    if (Button == kButton_B && Context.State != kRomBrowserLoading)
    {
        Context.TrackingLoad = false;
        if (!AtRoot() && Context.Source.Parent != NULL)
        {
            size_t Count = 0, Selected = 0;
            const esp_err_t Result = Context.Source.Parent(&Count, &Selected);
            SetCatalogResult(Result, Count, Selected);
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
        else if (Button == kButton_A)
        {
            if (IsDirectory(Context.Selected) && Context.Source.Enter != NULL)
            {
                size_t Count = 0;
                const esp_err_t Result = Context.Source.Enter(Context.Selected, &Count);
                SetCatalogResult(Result, Count, 0);
                return kOSD_Result_Ok;
            }
            const char *pName = Context.Source.NameAt(Context.Selected);
            {
                char Raw[256];
                snprintf(Raw, sizeof(Raw), "%s", pName != NULL ? pName : "");
                char *pDot = strrchr(Raw, '.');
                if (pDot != NULL) *pDot = '\0';
                OSD_NameText(Raw, Context.CurrentName, sizeof(Context.CurrentName), true);
            }
            portENTER_CRITICAL(&ContextLock);
            Context.TrackingLoad = true;
            Context.State = kRomBrowserLoading;
            Context.Progress = 0;
            Context.RenderValid = false;
            portEXIT_CRITICAL(&ContextLock);
            const esp_err_t Result = Context.Source.Start(pName);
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

OSD_Result_t RomBrowserUI_OnTransition(void *pArg)
{
    (void)pArg;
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
