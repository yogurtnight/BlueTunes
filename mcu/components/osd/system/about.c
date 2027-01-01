#include "about.h"

#include "bluetunes_version.h"
#include "lvgl.h"
#include "menu_mgr.h"
#include "osd.h"
#include "tab_list.h"
#include "tab_shared.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

LV_IMG_DECLARE(img_arrow_up);
LV_IMG_DECLARE(img_arrow_down);

enum {
    kPageX = 76,
    kPageY = 46,
    kPageW = 70,

    kViewX = 14,
    kViewY = 42,
    kViewW = 124,
    kViewH = 64,
    kArrowX = 141,

    kLine_px = 12,
    kHoldDelay_ms = 300,
    kHoldStep_px = 2,           // each pass, ~30 a second
    kTextSize = 2560,
};

// BlueTunes in blue, headings in the menu's pink, names white, the rest grey
// (LVGL's recolor).
#define BLUE "#3399ff "
#define HEAD "#ff3399 "
#define GREY "#999999 "
#define END "#\n"

static struct {
    lv_obj_t *pTitle, *pVersion, *pHint;        // the page
    lv_obj_t *pView, *pText, *pArrows[2];       // the credits
    char *pCredits;
    bool Open;
    int At, Max;
    Button_t Held;
    uint32_t HeldSince;
} Ctx;

static uint32_t Now_ms(void) { return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS); }

static void Delete(lv_obj_t **ppObj)
{
    if (*ppObj != NULL) lv_obj_del(*ppObj);
    *ppObj = NULL;
}

static lv_obj_t *PageLabel(lv_obj_t *pScreen, int Y, lv_style_t *pStyle, const char *pText)
{
    lv_obj_t *const pLabel = lv_label_create(pScreen);
    lv_obj_add_style(pLabel, pStyle, 0);
    lv_obj_set_pos(pLabel, kPageX, Y);
    lv_obj_set_width(pLabel, kPageW);
    lv_obj_set_style_text_align(pLabel, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text_static(pLabel, pText);
    return pLabel;
}

OSD_Result_t About_Draw(void *pArg)
{
    if (pArg == NULL) return kOSD_Result_Err_NullDataPtr;
    if (Ctx.pTitle != NULL) return kOSD_Result_Ok;
    lv_obj_t *const pScreen = pArg;
    Ctx.pTitle = PageLabel(pScreen, kPageY, OSD_GetStyleTextWhite(), "BlueTunes");
    Ctx.pVersion = PageLabel(pScreen, kPageY + 12, OSD_GetStyleTextGrey(), BLUETUNES_VERSION);
    Ctx.pHint = PageLabel(pScreen, kPageY + 36, OSD_GetStyleTextWhite(), Tr("A: Credits"));
    return kOSD_Result_Ok;
}

OSD_Result_t About_OnTransition(void *pArg)
{
    (void)pArg;
    Delete(&Ctx.pTitle);
    Delete(&Ctx.pVersion);
    Delete(&Ctx.pHint);
    return kOSD_Result_Ok;
}

OSD_Result_t About_OnButton(const Button_t Button, const ButtonState_t State, void *pArg)
{
    (void)pArg;
    if (Button != kButton_A || State != kButtonState_Pressed) return kOSD_Result_Ok;
    MenuMgr_Refresh();          // takes the list off the screen
    Ctx.Open = true;
    Ctx.At = 0;
    Ctx.Held = kButton_None;
    return kOSD_Result_Ok;
}

// Everyone whose work is in BlueTunes or its installer: see NOTICE.
static bool MakeCredits(void)
{
    Ctx.pCredits = malloc(kTextSize);
    if (Ctx.pCredits == NULL) return false;
    snprintf(Ctx.pCredits, kTextSize,
        BLUE "BlueTunes" END
        BLUETUNES_VERSION "\n"
        "\n"
        "Sam Lichtenstein\n"
        GREY "Claude (Anthropic)" END
        "\n"
        "© 2024-2026\n"
        "Sam Lichtenstein,\n"
        "Yogurt Night\nProductions, LLC\n"
        "\n"
        "%s\n"
        GREY "github.com/" END GREY "yogurtnight/BlueTunes" END
        "\n"
        HEAD "%s" END
        "ChroMagic\n" GREY "cursedtoast2" END
        "\n"
        "oss-chromatic-\nconsole-mcu\n" "oss-chromatic-\nconsole-fpga\n" GREY "ModRetro" END
        "\n"
        "Gameboy_MiSTer\n" GREY "MiSTer-devel" END GREY "Sorgelig" END
        "\n"
        "gameboy (MiST)\n" GREY "mist-devel" END GREY "Till Harbaum" END
        "\n"
        "T80\n" GREY "Daniel Wallner" END
        "\n"
        "SameBoy\n" GREY "LIJI32 (Lior Halphon)" END
        "\n"
        "BootROM palettes\n" GREY "rayjt9" END
        "\n"
        "uart-for-fpga\n" GREY "jakubcabal" END
        "\n"
        "USB, FPGA tools\n" GREY "GOWIN Semiconductor" END
        "\n"
        "minimp3\n" GREY "lieff" END
        "\n"
        "libretro-database\n" GREY "libretro, No-Intro" END
        "\n"
        "Game lists (CC BY-SA)\n" GREY "Wikipedia" END
        "\n"
        "LVGL\n" GREY "lvgl" END
        "\n"
        "ESP-IDF, esptool\n" GREY "Espressif" END
        "\n"
        "Zephyr (dlist)\n" GREY "Wind River Systems" END
        "\n"
        "fusion-pixel-font\nark-pixel-font\n" GREY "TakWolf" END
        "\n"
        "BoutiqueBitmap9x9\n" GREY "scott0107000" END
        "\n"
        "galmuri\n" GREY "quiple (Lee Minseo)" END
        "\n"
        "JF-Dot-K14\n"
        "\n"
        "openFPGALoader\n" GREY "trabucayre" END
        "\n"
        "libusb\n" GREY "libusb" END
        "\n"
        "\n"
        // Sam's words: the same in every language.
        "Dedicated to the memory of Fat Nucky, the cat who started it all.",
        Tr("Free software (GPLv3): copy it, change it and share it. No warranty."), Tr("Built on"));
    return true;
}

static void DrawCredits(lv_obj_t *pScreen)
{
    if (Ctx.pView == NULL)
    {
        if (!MakeCredits())
        {
            Ctx.Open = false;
            return;
        }
        Ctx.pView = lv_obj_create(pScreen);
        lv_obj_remove_style_all(Ctx.pView);
        lv_obj_set_pos(Ctx.pView, kViewX, kViewY);
        lv_obj_set_size(Ctx.pView, kViewW, kViewH);
        lv_obj_clear_flag(Ctx.pView, LV_OBJ_FLAG_SCROLLABLE);
        Ctx.pText = lv_label_create(Ctx.pView);
        lv_obj_add_style(Ctx.pText, OSD_GetStyleTextWhite(), 0);
        lv_obj_set_style_text_font(Ctx.pText, OSD_GetNameFont(), 0);
        lv_obj_set_style_text_line_space(Ctx.pText, 0, 0);
        lv_obj_set_style_text_align(Ctx.pText, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_recolor(Ctx.pText, true);
        lv_obj_set_width(Ctx.pText, kViewW);
        lv_label_set_text_static(Ctx.pText, Ctx.pCredits);
        lv_obj_update_layout(Ctx.pText);
        Ctx.Max = lv_obj_get_height(Ctx.pText) - kViewH;
        if (Ctx.Max < 0) Ctx.Max = 0;
        for (int k = 0; k < 2; ++k)
        {
            Ctx.pArrows[k] = lv_img_create(pScreen);
            lv_img_set_src(Ctx.pArrows[k], k == 0 ? &img_arrow_up : &img_arrow_down);
            lv_obj_set_pos(Ctx.pArrows[k], kArrowX, k == 0 ? kViewY + 2 : kViewY + kViewH - 8);
        }
    }

    // Held UP/DOWN goes on by itself.
    if (Ctx.Held != kButton_None)
    {
        if (!OSD_IsVisible() || (Button_GetHeld() & (1u << Ctx.Held)) == 0) Ctx.Held = kButton_None;
        else if (Now_ms() - Ctx.HeldSince >= kHoldDelay_ms) Ctx.At += Ctx.Held == kButton_Down ? kHoldStep_px : -kHoldStep_px;
    }
    if (Ctx.At > Ctx.Max) Ctx.At = Ctx.Max;
    if (Ctx.At < 0) Ctx.At = 0;
    OSD_SetPos(Ctx.pText, 0, -Ctx.At);
    for (int k = 0; k < 2; ++k)
    {
        const bool Hide = k == 0 ? Ctx.At == 0 : Ctx.At == Ctx.Max;
        if (Hide == lv_obj_has_flag(Ctx.pArrows[k], LV_OBJ_FLAG_HIDDEN)) continue;
        if (Hide) lv_obj_add_flag(Ctx.pArrows[k], LV_OBJ_FLAG_HIDDEN);
        else lv_obj_clear_flag(Ctx.pArrows[k], LV_OBJ_FLAG_HIDDEN);
    }
}

OSD_Result_t About_DrawTab(void *pArg)
{
    if (pArg == NULL) return kOSD_Result_Err_NullDataPtr;
    if (Ctx.Open) DrawCredits(((Tab_DrawCtx_t *)pArg)->pScreen);
    return Ctx.Open ? kOSD_Result_Ok : TabList_Draw(pArg);
}

OSD_Result_t About_OnTabButton(const Button_t Button, const ButtonState_t State, void *pArg)
{
    if (!Ctx.Open) return Tab_OnButton(Button, State, pArg);
    if (State != kButtonState_Pressed) return kOSD_Result_Ok;
    if (Button == kButton_B) MenuMgr_Refresh();
    if (Button == kButton_Up || Button == kButton_Down)
    {
        Ctx.At += Button == kButton_Down ? kLine_px : -kLine_px;
        Ctx.Held = Button;
        Ctx.HeldSince = Now_ms();
    }
    return kOSD_Result_Ok;
}

OSD_Result_t About_OnTabTransition(void *pArg)
{
    Ctx.Open = false;
    Delete(&Ctx.pView);         // (its text too)
    Ctx.pText = NULL;
    Delete(&Ctx.pArrows[0]);
    Delete(&Ctx.pArrows[1]);
    free(Ctx.pCredits);
    Ctx.pCredits = NULL;
    return TabList_OnTransition(pArg);
}

uint16_t About_ClaimedButtons(void)
{
    return Ctx.Open ? (uint16_t)((1u << kButton_Left) | (1u << kButton_Right)) : 0;
}
