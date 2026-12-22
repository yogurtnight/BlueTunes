#include "home_ui.h"

#include "button.h"
#include "osd.h"
#include "osd_shared.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stddef.h>
#include <stdint.h>

enum {
    kRows = 6,
    kRowX = 24,
    kRowY = 40,
    kRowHeight = 13,
    kReopenAfter_ms = 300,
    kReopenEvery_ms = 1000,
};

typedef enum {
    kRow_Cartridge,
    kRow_CartridgeGb,       // GAME BOY MODE (shown only when the FPGA can)
    kRow_SdGames,
    kRow_Music,
    kRow_Settings,
    kRow_BootMenu,
} Row_t;

static struct {
    const HomeUIBackend_t *pB;
    bool Active;            // HOME owns the screen
    bool WantHome;          // show it when the menu is (back) up
    bool WasHeld;
    uint32_t HiddenSince;
    uint32_t LastReopen;
    size_t Selected;
    bool RenderValid;
    lv_obj_t *pPanel;
    lv_obj_t *pTitle;
    lv_obj_t *pSubtitle;
    lv_obj_t *pRows[kRows];
    lv_obj_t *pSelection;
    lv_obj_t *pHint;
} Ctx;

static uint32_t Now_ms(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

void HomeUI_RegisterBackend(const HomeUIBackend_t *pBackend)
{
    Ctx.pB = pBackend;
}

bool HomeUI_IsActive(void)
{
    return Ctx.Active;
}

static bool RowShown(size_t Row)
{
    if (Row != kRow_CartridgeGb) return true;
    return Ctx.pB != NULL && Ctx.pB->PlayCartridgeGbMode != NULL && Ctx.pB->CanPlayGbMode != NULL &&
           Ctx.pB->CanPlayGbMode();
}

static lv_obj_t *Label(lv_obj_t *pParent, int X, int Y, int Width)
{
    lv_obj_t *pLabel = lv_label_create(pParent);
    lv_obj_add_style(pLabel, OSD_GetStyleTextWhite(), 0);
    lv_obj_set_pos(pLabel, X, Y);
    lv_obj_set_width(pLabel, Width);
    // CLIP, not DOT: LVGL's DOT mode writes "..." into the text itself, and
    // these texts are constants in flash (a store there crashes).
    lv_label_set_long_mode(pLabel, LV_LABEL_LONG_CLIP);
    return pLabel;
}

static void CreateObjects(lv_obj_t *pScreen, lv_color_t Accent)
{
    // Whole screen: whatever the held game left on the LCD stays hidden.
    Ctx.pPanel = lv_obj_create(pScreen);
    lv_obj_remove_style_all(Ctx.pPanel);
    lv_obj_set_pos(Ctx.pPanel, 0, 0);
    lv_obj_set_size(Ctx.pPanel, 160, 144);
    lv_obj_set_style_bg_color(Ctx.pPanel, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(Ctx.pPanel, LV_OPA_COVER, 0);
    lv_obj_clear_flag(Ctx.pPanel, LV_OBJ_FLAG_SCROLLABLE);

    Ctx.pTitle = Label(Ctx.pPanel, 16, 12, 128);
    lv_obj_set_style_text_color(Ctx.pTitle, Accent, 0);
    lv_label_set_text(Ctx.pTitle, "CHROMATIC");
    Ctx.pSubtitle = Label(Ctx.pPanel, 16, 24, 128);
    lv_obj_set_style_text_color(Ctx.pSubtitle, lv_color_hex(0x999999), 0);
    lv_label_set_text(Ctx.pSubtitle, "NO GAME RUNNING");

    Ctx.pSelection = lv_obj_create(Ctx.pPanel);
    lv_obj_remove_style_all(Ctx.pSelection);
    lv_obj_set_size(Ctx.pSelection, 124, kRowHeight - 2);
    lv_obj_set_style_border_color(Ctx.pSelection, Accent, 0);
    lv_obj_set_style_border_width(Ctx.pSelection, 1, 0);
    for (size_t Row = 0; Row < kRows; ++Row)
        Ctx.pRows[Row] = Label(Ctx.pPanel, kRowX, kRowY + (int)Row * kRowHeight, 116);
    Ctx.pHint = Label(Ctx.pPanel, 16, 122, 128);
    lv_obj_set_style_text_color(Ctx.pHint, lv_color_hex(0x999999), 0);
    lv_label_set_text(Ctx.pHint, "A: SELECT");
    Ctx.RenderValid = false;
}

static void DeleteObjects(void)
{
    if (Ctx.pPanel != NULL) lv_obj_del(Ctx.pPanel);     // and everything on it
    Ctx.pPanel = NULL;
    Ctx.pTitle = Ctx.pSubtitle = Ctx.pSelection = Ctx.pHint = NULL;
    for (size_t Row = 0; Row < kRows; ++Row) Ctx.pRows[Row] = NULL;
}

static void Leave(void)
{
    Ctx.Active = false;
    DeleteObjects();
}

static void Render(void)
{
    if (Ctx.RenderValid) return;
    Ctx.RenderValid = true;
    static const char *const kNames[kRows] = {
        [kRow_Cartridge] = "PLAY CARTRIDGE",
        [kRow_CartridgeGb] = "PLAY IN GB MODE",
        [kRow_SdGames] = "SD GAMES",
        [kRow_Music] = "MUSIC MODE",
        [kRow_Settings] = "SETTINGS",
        [kRow_BootMenu] = NULL,
    };
    if (!RowShown(Ctx.Selected)) Ctx.Selected = kRow_Cartridge;
    int Shown = 0, SelectedAt = 0;
    for (size_t Row = 0; Row < kRows; ++Row)
    {
        if (!RowShown(Row))
        {
            lv_obj_add_flag(Ctx.pRows[Row], LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_clear_flag(Ctx.pRows[Row], LV_OBJ_FLAG_HIDDEN);
        if (Row == Ctx.Selected) SelectedAt = Shown;
        lv_obj_set_pos(Ctx.pRows[Row], kRowX, kRowY + Shown * kRowHeight);
        ++Shown;
        const bool Selected = Row == Ctx.Selected;
        lv_obj_set_style_text_color(Ctx.pRows[Row], lv_color_hex(Selected ? 0xffffff : 0x999999), 0);
        if (Row == kRow_BootMenu)
            lv_label_set_text(Ctx.pRows[Row],
                Ctx.pB->GetBootMenu() ? "BOOT MENU: ON" : "BOOT MENU: OFF");
        else
            lv_label_set_text(Ctx.pRows[Row], kNames[Row]);
    }
    lv_obj_set_pos(Ctx.pSelection, kRowX - 3, kRowY - 2 + SelectedAt * kRowHeight);
}

bool HomeUI_Update(lv_obj_t *pScreen, lv_color_t Accent, bool *pEntered)
{
    *pEntered = false;
    if (Ctx.pB == NULL || pScreen == NULL) return false;

    if (!Ctx.pB->IsGameHeld())
    {
        if (Ctx.Active) Leave();
        Ctx.WasHeld = false;
        Ctx.WantHome = false;
        return false;
    }

    // No game running: just started held, or a game was exited.
    if (!Ctx.WasHeld)
    {
        Ctx.WasHeld = true;
        Ctx.WantHome = true;
        Ctx.Selected = kRow_Cartridge;
    }

    if (!OSD_IsVisible())
    {
        // The menu can't stay closed with nothing behind it: open it again,
        // with HOME on top.
        const uint32_t Now = Now_ms();
        if (Ctx.HiddenSince == 0) Ctx.HiddenSince = Now;
        Ctx.WantHome = true;
        const bool OtherReopens = Ctx.pB->KeepsMenuOpen != NULL && Ctx.pB->KeepsMenuOpen();
        if (!OtherReopens && Now - Ctx.HiddenSince >= kReopenAfter_ms &&
            (Ctx.LastReopen == 0 || Now - Ctx.LastReopen >= kReopenEvery_ms))
        {
            Ctx.LastReopen = Now;
            Ctx.pB->ReopenMenu();
        }
        return Ctx.Active;
    }
    Ctx.HiddenSince = 0;

    if (Ctx.WantHome && !Ctx.Active)
    {
        Ctx.WantHome = false;
        Ctx.Active = true;
        *pEntered = true;
        CreateObjects(pScreen, Accent);
    }
    if (!Ctx.Active) return false;
    if (Ctx.pPanel == NULL) CreateObjects(pScreen, Accent);
    lv_obj_move_foreground(Ctx.pPanel);
    Render();
    return true;
}

HomeUIGo_t HomeUI_OnButton(Button_t Button, ButtonState_t State)
{
    if (!Ctx.Active || Ctx.pB == NULL || State != kButtonState_Pressed) return kHomeUI_GoNowhere;
    switch (Button)
    {
        case kButton_Up:
            do Ctx.Selected = Ctx.Selected == 0 ? kRows - 1 : Ctx.Selected - 1;
            while (!RowShown(Ctx.Selected));
            Ctx.RenderValid = false;
            return kHomeUI_GoNowhere;
        case kButton_Down:
            do Ctx.Selected = (Ctx.Selected + 1) % kRows;
            while (!RowShown(Ctx.Selected));
            Ctx.RenderValid = false;
            return kHomeUI_GoNowhere;
        case kButton_A:
            break;
        default:
            return kHomeUI_GoNowhere;
    }
    switch ((Row_t)Ctx.Selected)
    {
        case kRow_Cartridge:
            Leave();
            Ctx.pB->PlayCartridge();
            return kHomeUI_GoNowhere;
        case kRow_CartridgeGb:
            Leave();
            Ctx.pB->PlayCartridgeGbMode();
            return kHomeUI_GoNowhere;
        case kRow_SdGames:
            Leave();
            return kHomeUI_GoSdGames;
        case kRow_Music:
            Leave();
            return kHomeUI_GoMusic;
        case kRow_Settings:
            Leave();
            return kHomeUI_GoSettings;
        case kRow_BootMenu:
            Ctx.pB->SetBootMenu(!Ctx.pB->GetBootMenu());
            Ctx.RenderValid = false;
            return kHomeUI_GoNowhere;
    }
    return kHomeUI_GoNowhere;
}
