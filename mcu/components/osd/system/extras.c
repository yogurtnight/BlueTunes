#include "extras.h"

#include "about.h"
#include "bricks.h"
#include "calculator.h"
#include "countdown.h"
#include "lang.h"
#include "menu_mgr.h"
#include "osd.h"
#include "high_scores.h"
#include "ping_pong.h"
#include "quiz_ui.h"
#include "stopwatch.h"
#include "tab_shared.h"

#include <string.h>

enum {
    kPageX = 76,
    kPageW = 70,
    kPageY = 46,

    // The lists, as in the AUDIO tab
    kRows = 5,
    kListX = 18,
    kListY = 42,
    kListW = 126,
    kRowHeight = 12,
    kNameRaise = 3,             // (the name font has room for accents)
    kHintY = 101,
};

// ---------------------------------------------------------------------------
// What's in it
// ---------------------------------------------------------------------------
typedef struct {
    const char *pName;
    const ExtrasApp_t *const *pApps;
    uint8_t Count;
} Category_t;

static const ExtrasApp_t *const kGames[] = { &QuizUI_App, &PingPong_App, &Bricks_App, &HighScores_App };
static const ExtrasApp_t *const kApplications[] = { &Calculator_App, &Stopwatch_App, &Countdown_App };

static const Category_t kCategories[] = {
    { "Games",        kGames,        ARRAY_SIZE(kGames) },
    { "Applications", kApplications, ARRAY_SIZE(kApplications) },
};
_Static_assert(ARRAY_SIZE(kCategories) <= kRows && ARRAY_SIZE(kGames) <= kRows && ARRAY_SIZE(kApplications) <= kRows,
               "longer lists need scrolling");

static struct {
    lv_obj_t *pTitle, *pOpenHint;       // the page beside the SYSTEM list
    bool Open;
    const Category_t *pCategory;        // NULL: the list of categories
    const ExtrasApp_t *pApp;            // NULL: a list
    uint8_t AtCategory, AtApp;
    bool Drawn;
    lv_obj_t *pNames[kRows], *pMore[kRows], *pSelection, *pHint;
} Ctx;

static void Delete(lv_obj_t **ppObj)
{
    if (*ppObj != NULL) lv_obj_del(*ppObj);
    *ppObj = NULL;
}

// ---------------------------------------------------------------------------
// The menu item
// ---------------------------------------------------------------------------
static lv_obj_t *PageLabel(lv_obj_t *pScreen, int Y, const char *pText)
{
    lv_obj_t *const pLabel = lv_label_create(pScreen);
    lv_obj_add_style(pLabel, OSD_GetStyleTextWhite(), 0);
    lv_obj_set_pos(pLabel, kPageX, Y);
    lv_obj_set_width(pLabel, kPageW);
    lv_obj_set_style_text_align(pLabel, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text_static(pLabel, pText);
    return pLabel;
}

OSD_Result_t Extras_Draw(void *pArg)
{
    if (pArg == NULL) return kOSD_Result_Err_NullDataPtr;
    if (Ctx.pTitle != NULL) return kOSD_Result_Ok;
    Ctx.pTitle = PageLabel(pArg, kPageY, Tr("Extras"));
    Ctx.pOpenHint = PageLabel(pArg, kPageY + 36, Tr("A: Open"));
    return kOSD_Result_Ok;
}

OSD_Result_t Extras_OnTransition(void *pArg)
{
    (void)pArg;
    Delete(&Ctx.pTitle);
    Delete(&Ctx.pOpenHint);
    return kOSD_Result_Ok;
}

OSD_Result_t Extras_OnButton(const Button_t Button, const ButtonState_t State, void *pArg)
{
    (void)pArg;
    if (Button != kButton_A || State != kButtonState_Pressed) return kOSD_Result_Ok;
    MenuMgr_Refresh();          // takes the list off the screen
    Ctx.Open = true;
    Ctx.pCategory = NULL;
    Ctx.pApp = NULL;
    Ctx.AtCategory = Ctx.AtApp = 0;
    Ctx.Drawn = false;
    return kOSD_Result_Ok;
}

// ---------------------------------------------------------------------------
// The lists
// ---------------------------------------------------------------------------
static size_t RowCount(void)
{
    return Ctx.pCategory != NULL ? Ctx.pCategory->Count : ARRAY_SIZE(kCategories);
}

static size_t Selected(void)
{
    return Ctx.pCategory != NULL ? Ctx.AtApp : Ctx.AtCategory;
}

static lv_obj_t *ListLabel(lv_obj_t *pScreen, int X, int Y, int Width)
{
    lv_obj_t *pLabel = lv_label_create(pScreen);
    lv_obj_add_style(pLabel, OSD_GetStyleTextWhite(), 0);
    OSD_SetScrollStyle(pLabel);
    // Room for accents and kanji (3 px higher, it is taller)
    const bool NameFont = Lang_Get() != kLang_English;
    if (NameFont) lv_obj_set_style_text_font(pLabel, OSD_GetNameFont(), 0);
    lv_obj_set_pos(pLabel, X, Y - (NameFont ? kNameRaise : 0));
    lv_obj_set_width(pLabel, Width);
    lv_label_set_text(pLabel, "");
    return pLabel;
}

static void DrawLists(lv_obj_t *pScreen, lv_color_t Accent)
{
    if (Ctx.pSelection == NULL)
    {
        Ctx.pSelection = lv_obj_create(pScreen);
        lv_obj_remove_style_all(Ctx.pSelection);
        lv_obj_set_size(Ctx.pSelection, kListW + 4, kRowHeight + 1);
        lv_obj_set_style_border_color(Ctx.pSelection, Accent, 0);
        lv_obj_set_style_border_width(Ctx.pSelection, 1, 0);
        for (int k = 0; k < kRows; ++k)
        {
            Ctx.pNames[k] = ListLabel(pScreen, kListX, kListY + k * kRowHeight, kListW - 10);
            Ctx.pMore[k] = ListLabel(pScreen, kListX + kListW - 10, kListY + k * kRowHeight, 10);
            lv_obj_set_style_text_align(Ctx.pMore[k], LV_TEXT_ALIGN_RIGHT, 0);
        }
        Ctx.pHint = ListLabel(pScreen, kListX + 2, kHintY, kListW);
        lv_label_set_long_mode(Ctx.pHint, LV_LABEL_LONG_SCROLL_CIRCULAR);
        Ctx.Drawn = false;
    }
    if (Ctx.Drawn) return;
    Ctx.Drawn = true;
    for (size_t k = 0; k < kRows; ++k)
    {
        const bool Used = k < RowCount(), This = k == Selected();
        const ExtrasApp_t *const pApp = Used && Ctx.pCategory != NULL ? Ctx.pCategory->pApps[k] : NULL;
        const char *const pName = !Used ? "" : pApp == NULL ? Tr(kCategories[k].pName) :
                                  pApp->OwnName ? pApp->pName : Tr(pApp->pName);
        // Like EXIT GAME among the ROMs: a solid button, so it can't be taken for a game.
        const bool IsButton = pApp != NULL && pApp->IsButton;
        lv_obj_set_width(Ctx.pNames[k], IsButton ? kListW : kListW - 10);
        lv_obj_set_height(Ctx.pNames[k], !IsButton ? LV_SIZE_CONTENT : Lang_Get() != kLang_English ? kRowHeight : kRowHeight - 2);
        lv_obj_set_style_bg_color(Ctx.pNames[k], lv_color_hex(This ? 0xff3399 : 0x99205c), 0);
        lv_obj_set_style_bg_opa(Ctx.pNames[k], IsButton ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_text_align(Ctx.pNames[k], IsButton ? LV_TEXT_ALIGN_CENTER : LV_TEXT_ALIGN_LEFT, 0);
        if (This) lv_obj_set_style_border_color(Ctx.pSelection, IsButton ? lv_color_white() : Accent, 0);
        const lv_color_t Color = lv_color_hex(This || IsButton ? 0xffffff : 0x999999);
        lv_obj_set_style_text_color(Ctx.pNames[k], Color, 0);
        lv_obj_set_style_text_color(Ctx.pMore[k], Color, 0);
        lv_label_set_text(Ctx.pNames[k], pName);
        lv_label_set_text(Ctx.pMore[k], Used && pApp == NULL ? ">" : "");
    }
    lv_obj_set_pos(Ctx.pSelection, kListX - 2, kListY + (int)Selected() * kRowHeight - 3);
    const char *const pHint = Ctx.pCategory != NULL ? Ctx.pCategory->pApps[Ctx.AtApp]->pHint : NULL;
    OSD_SetText(Ctx.pHint, Tr(pHint != NULL ? pHint : "A: Open   B: Back"));
}

static void DeleteLists(void)
{
    for (int k = 0; k < kRows; ++k)
    {
        Delete(&Ctx.pNames[k]);
        Delete(&Ctx.pMore[k]);
    }
    Delete(&Ctx.pSelection);
    Delete(&Ctx.pHint);
}

static void CloseApp(void)
{
    if (Ctx.pApp == NULL) return;
    Ctx.pApp->Close();
    Ctx.pApp = NULL;
    Ctx.Drawn = false;
}

// ---------------------------------------------------------------------------
// The SYSTEM tab
// ---------------------------------------------------------------------------
OSD_Result_t Extras_DrawTab(void *pArg)
{
    if (!Ctx.Open) return About_DrawTab(pArg);
    if (pArg == NULL) return kOSD_Result_Err_NullDataPtr;
    const Tab_DrawCtx_t *const pDraw = pArg;
    if (Ctx.pApp != NULL) Ctx.pApp->Draw(pDraw->pScreen, pDraw->AccentColor);
    else DrawLists(pDraw->pScreen, pDraw->AccentColor);
    return kOSD_Result_Ok;
}

OSD_Result_t Extras_OnTabButton(const Button_t Button, const ButtonState_t State, void *pArg)
{
    if (!Ctx.Open) return About_OnTabButton(Button, State, pArg);
    if (State != kButtonState_Pressed) return kOSD_Result_Ok;
    if (Ctx.pApp != NULL)
    {
        if (!Ctx.pApp->OnButton(Button)) CloseApp();
        return kOSD_Result_Ok;
    }
    uint8_t *const pAt = Ctx.pCategory != NULL ? &Ctx.AtApp : &Ctx.AtCategory;
    const size_t Count = RowCount();
    Ctx.Drawn = false;
    switch (Button)
    {
        case kButton_Up:
            *pAt = (uint8_t)((*pAt + Count - 1) % Count);
            break;
        case kButton_Down:
            *pAt = (uint8_t)((*pAt + 1) % Count);
            break;
        case kButton_A:
            if (Ctx.pCategory == NULL)
            {
                Ctx.pCategory = &kCategories[Ctx.AtCategory];
                Ctx.AtApp = 0;
            }
            else
            {
                const ExtrasApp_t *const pApp = Ctx.pCategory->pApps[Ctx.AtApp];
                if (pApp->Open()) Ctx.pApp = pApp;
            }
            break;
        case kButton_B:
            if (Ctx.pCategory != NULL) Ctx.pCategory = NULL;
            else MenuMgr_Refresh();     // back to the SYSTEM list
            break;
        default:
            break;
    }
    return kOSD_Result_Ok;
}

OSD_Result_t Extras_OnTabTransition(void *pArg)
{
    CloseApp();
    DeleteLists();
    Ctx.Open = false;
    return About_OnTabTransition(pArg);
}

uint16_t Extras_ClaimedButtons(void)
{
    if (!Ctx.Open) return About_ClaimedButtons();
    return Ctx.pApp != NULL ? (uint16_t)((1u << kButton_Left) | (1u << kButton_Right) | Ctx.pApp->Buttons) : 0;
}
