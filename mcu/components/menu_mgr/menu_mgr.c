#include "menu_mgr.h"

#include "osd_shared.h"
#include "lvgl.h"
#include "esp_log.h"
#include "button.h"
#include "home_ui.h"
#include "audio_ui.h"

#include <stddef.h>
#include <stdint.h>

LV_IMG_DECLARE(menu_status);
LV_IMG_DECLARE(menu_backups_accent);

static const uint8_t BackupGlyphData[] = {
    0x7c, 0x82, 0xb9, 0x81, 0xbd, 0xa5, 0xbd, 0x81, 0xbd, 0x7e,
};
static const lv_img_dsc_t BackupGlyph = {
    .header.cf = LV_IMG_CF_ALPHA_1BIT,
    .header.w = 8,
    .header.h = 10,
    .data_size = sizeof(BackupGlyphData),
    .data = BackupGlyphData,
};

static const uint8_t BackupTitleData[] = {
    0xfe, 0x0f, 0x07, 0xe3, 0x9c, 0xe7, 0x3f, 0x87, 0xf0,
    0xff, 0x1f, 0x8f, 0xf3, 0xb8, 0xe7, 0x3f, 0xcf, 0xe0,
    0xe7, 0x3b, 0xce, 0x63, 0xf0, 0xe7, 0x39, 0xce, 0x00,
    0xfe, 0x39, 0xce, 0x03, 0xe0, 0xe7, 0x3f, 0x8f, 0xe0,
    0xff, 0x3f, 0xce, 0x03, 0xf0, 0xe7, 0x3f, 0x07, 0xf0,
    0xe7, 0x3f, 0xce, 0x73, 0xf8, 0xe7, 0x38, 0x00, 0x70,
    0xfe, 0x39, 0xcf, 0xe3, 0xbc, 0xfe, 0x38, 0x0f, 0xe0,
    0xfc, 0x31, 0x87, 0xc3, 0x18, 0x7c, 0x30, 0x0f, 0xc0,
};
static const lv_img_dsc_t BackupTitle = {
    .header.cf = LV_IMG_CF_ALPHA_1BIT,
    .header.w = 70,
    .header.h = 8,
    .data_size = sizeof(BackupTitleData),
    .data = BackupTitleData,
};

// AUDIO tab: a beamed pair of eighth notes, drawn in the same outline style.
static const uint8_t AudioGlyphData[] = {
    0x1f, 0x11, 0x1f, 0x11, 0x11, 0x11, 0x77, 0xf7, 0xf7, 0x62,
};

static const lv_img_dsc_t AudioGlyph = {
    .header.cf = LV_IMG_CF_ALPHA_1BIT,
    .header.w = 8,
    .header.h = 10,
    .data_size = sizeof(AudioGlyphData),
    .data = AudioGlyphData,
};

// "AUDIO" in the same block lettering as the BACKUPS title.
static const uint8_t AudioTitleData[] = {
    0x3c, 0x39, 0xcf, 0xc3, 0x8f, 0xc0,
    0x7e, 0x39, 0xcf, 0xe3, 0x9f, 0xe0,
    0xef, 0x39, 0xce, 0xf3, 0x9c, 0xe0,
    0xe7, 0x39, 0xce, 0x73, 0x9c, 0xe0,
    0xff, 0x39, 0xce, 0x73, 0x9c, 0xe0,
    0xff, 0x39, 0xce, 0x73, 0x9c, 0xe0,
    0xe7, 0x3f, 0x8f, 0xe3, 0x9f, 0xc0,
    0xc6, 0x1f, 0x0f, 0xc3, 0x0f, 0x80,
};

static const lv_img_dsc_t AudioTitle = {
    .header.cf = LV_IMG_CF_ALPHA_1BIT,
    .header.w = 43,
    .header.h = 8,
    .data_size = sizeof(AudioTitleData),
    .data = AudioTitleData,
};

// Tabs drawn as small buttons to the right of the stock tab strip.
typedef struct ExtraTab {
    TabID_t ID;
    int X;
    const lv_img_dsc_t *pGlyph;
    const lv_img_dsc_t *pTitle;
} ExtraTab_t;

static const ExtraTab_t ExtraTabs[] = {
    { kTabID_Backups, 108, &BackupGlyph, &BackupTitle },
    { kTabID_Audio,   126, &AudioGlyph,  &AudioTitle  },
};

typedef struct MenuMgrCtx
{
    TabID_t eCurTab;
    MenuTab_t* pMenus[kNumTabIDs];
    lv_obj_t *pBackupTab;
    lv_obj_t *pAudioTab;
    lv_obj_t *pBackupFrameAccent;
    lv_obj_t *pInactiveSystem;
    lv_obj_t *pBackupTitle;
    lv_obj_t *pTitleCover;          // other languages: over the English title in the picture
    lv_obj_t *pTitleText[2];
} MenuMgrCtx_t;

const lv_point_t _MenuOrigin_px = {
    .x = 8,
    .y = 7,
};

static MenuMgrCtx_t _Ctx;
static const char* TAG = "MenuMgr";
static OSD_Result_t MenuMgr_OnButton(const Button_t Button, const ButtonState_t State, void *arg);
static OSD_Result_t MenuMgr_Draw(void* arg);
static OSD_Result_t MenuMgr_OnTransition(void *arg);
static void MenuMgr_NextTab(void);
static void MenuMgr_PrevTab(void);

static lv_obj_t *Box(lv_obj_t *pScreen, int X, int Y, int Width, int Height)
{
    lv_obj_t *pBox = lv_obj_create(pScreen);
    lv_obj_remove_style_all(pBox);
    lv_obj_set_pos(pBox, X, Y);
    lv_obj_set_size(pBox, Width, Height);
    lv_obj_clear_flag(pBox, LV_OBJ_FLAG_SCROLLABLE);
    return pBox;
}

static bool IsExtraTab(TabID_t ID)
{
    for (size_t k = 0; k < ARRAY_SIZE(ExtraTabs); ++k)
    {
        if (ExtraTabs[k].ID == ID) return true;
    }
    return false;
}

static lv_obj_t *DrawExtraTabButton(lv_obj_t *pScreen, const ExtraTab_t *pTab)
{
    const bool Selected = _Ctx.eCurTab == pTab->ID;
    const lv_color_t Accent = Selected ? _Ctx.pMenus[_Ctx.eCurTab]->Accent
                                      : lv_color_black();
    const lv_color_t Color = lv_color_hex(Selected ? 0xffffff : 0x666666);
    lv_obj_t *pButton = Box(pScreen, pTab->X, 7, 17, 16);
    lv_obj_set_style_bg_color(pButton, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(pButton, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(pButton, Selected ? Accent : Color, 0);
    lv_obj_set_style_border_width(pButton, 1, 0);
    lv_obj_set_style_radius(pButton, 3, 0);
    lv_obj_t *pGlyph = lv_img_create(pButton);
    lv_img_set_src(pGlyph, pTab->pGlyph);
    lv_obj_center(pGlyph);
    lv_obj_set_style_img_recolor(pGlyph, Color, 0);
    lv_obj_set_style_img_recolor_opa(pGlyph, LV_OPA_COVER, 0);

    if (Selected)
    {
        // The extra tabs reuse the SYSTEM tab's header image, so cover its
        // highlighted SYSTEM button with an unselected one, then draw our title.
        const lv_color_t TabAccent = _Ctx.pMenus[_Ctx.eCurTab]->Accent;
        _Ctx.pInactiveSystem = Box(pScreen, 88, 7, 19, 16);
        lv_obj_set_style_bg_color(_Ctx.pInactiveSystem, lv_color_hex(0xff00ff), 0);
        lv_obj_set_style_bg_opa(_Ctx.pInactiveSystem, LV_OPA_COVER, 0);
        lv_obj_t *pStock = lv_img_create(_Ctx.pInactiveSystem);
        lv_img_set_src(pStock, &menu_status);
        lv_obj_set_pos(pStock, -80, 0);
        lv_obj_t *pBorder = Box(_Ctx.pInactiveSystem, 0, 15, 19, 1);
        lv_obj_set_style_bg_color(pBorder, TabAccent, 0);
        lv_obj_set_style_bg_opa(pBorder, LV_OPA_COVER, 0);
        _Ctx.pBackupTitle = Box(pScreen, 20, 29, 76, 8);
        lv_obj_set_style_bg_color(_Ctx.pBackupTitle, TabAccent, 0);
        lv_obj_set_style_bg_opa(_Ctx.pBackupTitle, LV_OPA_COVER, 0);
        lv_obj_t *pTitle = lv_img_create(_Ctx.pBackupTitle);
        lv_img_set_src(pTitle, pTab->pTitle);
        lv_obj_set_style_img_recolor(pTitle, lv_color_black(), 0);
        lv_obj_set_style_img_recolor_opa(pTitle, LV_OPA_COVER, 0);
        lv_obj_set_pos(pTitle, 0, 0);
    }
    return pButton;
}

// The titles are part of the pictures, in English. In other languages, one is
// written over it (Latin and Cyrillic letters twice, 1 px apart: bold).
static void DrawTitle(lv_obj_t *pScreen)
{
    static const char *const kTitles[kNumTabIDs] = {
        [kTabID_Status] = "HOME",      [kTabID_Display] = "DISPLAY", [kTabID_Controls] = "CONTROLS",
        [kTabID_Palette] = "PALETTE",  [kTabID_System] = "SYSTEM",   [kTabID_Backups] = "BACKUPS",
        [kTabID_Audio] = "AUDIO",
    };
    if (Lang_Get() == kLang_English || _Ctx.pTitleCover != NULL) return;
    _Ctx.pTitleCover = Box(pScreen, 18, 28, 78, 9);
    // (the picture's bar: on three pages not quite the accent color)
    const lv_color_t Bar = _Ctx.eCurTab == kTabID_Display ? lv_color_hex(0xffe600) :
                           _Ctx.eCurTab == kTabID_Palette ? lv_color_hex(0x9450de) :
                           _Ctx.eCurTab == kTabID_System  ? lv_color_hex(0xff349c) :
                           _Ctx.pMenus[_Ctx.eCurTab]->Accent;
    lv_obj_set_style_bg_color(_Ctx.pTitleCover, Bar, 0);
    lv_obj_set_style_bg_opa(_Ctx.pTitleCover, LV_OPA_COVER, 0);
    for (size_t k = 0; k < (Lang_IsTall() ? 1 : 2); ++k)
    {
        _Ctx.pTitleText[k] = lv_label_create(pScreen);
        lv_obj_add_style(_Ctx.pTitleText[k], OSD_GetStyleTextBlack(), 0);
        if (!Lang_IsTall()) lv_obj_set_style_text_letter_space(_Ctx.pTitleText[k], 1, 0);
        lv_label_set_text_static(_Ctx.pTitleText[k], Tr(kTitles[_Ctx.eCurTab]));
        lv_obj_set_pos(_Ctx.pTitleText[k], 20 + (int)k, 29);
    }
}

static void DrawExtraTabs(lv_obj_t *pScreen)
{
    if (_Ctx.pBackupTab != NULL) return;
    _Ctx.pBackupTab = DrawExtraTabButton(pScreen, &ExtraTabs[0]);
    _Ctx.pAudioTab = DrawExtraTabButton(pScreen, &ExtraTabs[1]);
}

OSD_Result_t MenuMgr_Initialize(OSD_Widget_t* const pWidget, lv_obj_t *const pScreen)
{
    if (pScreen == NULL)
    {
        return kOSD_Result_Err_NullDataPtr;
    }

    if (sys_dnode_is_linked(&pWidget->Node))
    {
        return kOSD_Result_Err_MenuAlreadyInit;
    }

    pWidget->fnDraw = MenuMgr_Draw;
    pWidget->fnOnButton = MenuMgr_OnButton;
    pWidget->fnOnTransition = MenuMgr_OnTransition;

    _Ctx.eCurTab = kTabID_First;

    return kOSD_Result_Ok;
}

OSD_Result_t MenuMgr_AddTab(TabID_t eID, MenuTab_t *const pTab)
{
    if ((unsigned)eID >= kNumTabIDs)
    {
        return kOSD_Result_Err_InvalidTabID;
    }

    if ((pTab == NULL) || (pTab->pImageDesc == NULL))
    {
        return kOSD_Result_Err_NullDataPtr;
    }

    if ((_Ctx.pMenus[eID] != NULL) || (pTab->pImgObj != NULL))
    {
        return kOSD_Result_Err_MenuTabAlreadyInit;
    }

    _Ctx.pMenus[eID] = pTab;

    return kOSD_Result_Ok;
}

static OSD_Result_t MenuMgr_Draw(void* arg)
{
    if (arg == NULL)
    {
        return kOSD_Result_Err_NullDataPtr;
    }

    lv_obj_t *const pScreen = (lv_obj_t*)arg;

    // HOME (no game running) owns the whole screen while it is up; the tab
    // shown before cleans up when it takes over.
    bool Entered = false;
    HomeUIGo_t Go = kHomeUI_GoNowhere;
    if (HomeUI_Update(pScreen, lv_color_make(0xFF, 0x33, 0x99), &Entered, &Go))
    {
        if (Entered) MenuMgr_OnTransition(NULL);
        return kOSD_Result_Ok;
    }
    if (Go == kHomeUI_GoSettings) MenuMgr_SelectTab(kTabID_First);

    const TabID_t eID = _Ctx.eCurTab;

    if ((unsigned)eID >= kNumTabIDs)
    {
        return kOSD_Result_Err_InvalidTabID;
    }

    MenuTab_t *const pTab = _Ctx.pMenus[eID];
    if ((pTab == NULL) || (pTab->pImageDesc == NULL))
    {
        return kOSD_Result_Err_NullDataPtr;
    }

    if (pTab->pImgObj == NULL)
    {
        pTab->pImgObj = lv_img_create(pScreen);
        lv_obj_align(pTab->pImgObj , LV_ALIGN_TOP_LEFT, _MenuOrigin_px.x, _MenuOrigin_px.y);
    }

    OSD_SetImage(pTab->pImgObj, pTab->pImageDesc);
    if (IsExtraTab(eID) && _Ctx.pBackupFrameAccent == NULL)
    {
        _Ctx.pBackupFrameAccent = lv_img_create(pScreen);
        lv_img_set_src(_Ctx.pBackupFrameAccent, &menu_backups_accent);
        lv_obj_set_pos(_Ctx.pBackupFrameAccent, _MenuOrigin_px.x, _MenuOrigin_px.y);
        lv_obj_set_style_img_recolor(_Ctx.pBackupFrameAccent, pTab->Accent, 0);
        lv_obj_set_style_img_recolor_opa(_Ctx.pBackupFrameAccent, LV_OPA_COVER, 0);
    }
    DrawExtraTabs(pScreen);
    DrawTitle(pScreen);

    if (pTab->Widget.fnDraw != NULL)
    {
        Tab_DrawCtx_t Ctx = { pTab->Menu, pScreen, pTab->Accent };
        pTab->Widget.fnDraw(&Ctx);
    }

    return kOSD_Result_Ok;
}

static OSD_Result_t MenuMgr_OnButton(const Button_t Button, const ButtonState_t State, void *arg)
{
    (void)arg;

    const TabID_t eID = _Ctx.eCurTab;

    if ((unsigned)eID >= kNumTabIDs)
    {
        return kOSD_Result_Err_InvalidTabID;
    }

    MenuTab_t *const pTab = _Ctx.pMenus[eID];
    if (pTab == NULL)
    {
        ESP_LOGE(TAG, "no tab in %s", __func__ );
        return kOSD_Result_Err_NullDataPtr;
    }

    if (HomeUI_IsActive())
    {
        switch (HomeUI_OnButton(Button, State))
        {
            case kHomeUI_GoSdGames:  MenuMgr_SelectTab(kTabID_Backups); break;
            case kHomeUI_GoSettings: MenuMgr_SelectTab(kTabID_First); break;
            case kHomeUI_GoMusic:
                MenuMgr_SelectTab(kTabID_Audio);
                AudioUI_OpenMusicMode();
                break;
            default: break;
        }
        return kOSD_Result_Ok;
    }

    const uint16_t Claimed = pTab->fnClaimedButtons != NULL ? pTab->fnClaimedButtons() : 0;
    if ((Claimed & (1u << Button)) != 0)
    {
        if (pTab->Widget.fnOnButton != NULL)
        {
            const OSD_Result_t eResult = pTab->Widget.fnOnButton(Button, State, pTab->Menu);
            if (eResult != kOSD_Result_Ok)
            {
                ESP_LOGE(TAG, "%s OnButton call failed with %d", pTab->Widget.Name, eResult);
            }
        }
        return kOSD_Result_Ok;
    }

    switch (Button)
    {
        // Fall-through
        case kButton_B:
        case kButton_A:
        case kButton_Down:
        case kButton_Up:
            if (pTab->Widget.fnOnButton != NULL)
            {
                const OSD_Result_t eResult = pTab->Widget.fnOnButton(Button, State, pTab->Menu);

                if (eResult != kOSD_Result_Ok)
                {
                    ESP_LOGE(TAG, "%s OnButton call failed with %d", pTab->Widget.Name, eResult);
                }
            }
            break;
        case kButton_Left:
            if (State == kButtonState_Pressed)
            {
                MenuMgr_PrevTab();
            }
            break;
        case kButton_Right:
            if (State == kButtonState_Pressed)
            {
                MenuMgr_NextTab();
            }
            break;
        default:
            break;
    }

    return kOSD_Result_Ok;
}

void MenuMgr_SelectTab(TabID_t eID)
{
    if ((unsigned)eID >= kNumTabIDs || _Ctx.pMenus[eID] == NULL) return;
    // Clean up the old tab data
    MenuMgr_OnTransition(NULL);
    _Ctx.eCurTab = eID;
}

void MenuMgr_Refresh(void)
{
    MenuMgr_SelectTab(_Ctx.eCurTab);
}

static void MenuMgr_NextTab(void)
{
    TabID_t eNextID = _Ctx.eCurTab + 1;
    if (eNextID >= kNumTabIDs)
    {
        eNextID = kTabID_First;
    }

    // Clean up the old tab data
    MenuMgr_OnTransition(NULL);

    _Ctx.eCurTab = eNextID;
}

static void MenuMgr_PrevTab(void)
{
    TabID_t ePrevID = _Ctx.eCurTab - 1;
    if ((signed) ePrevID < 0)
    {
        ePrevID = kTabID_Last;
    }

    // Clean up the old tab data
    MenuMgr_OnTransition(NULL);

    _Ctx.eCurTab = ePrevID;
}

static OSD_Result_t MenuMgr_OnTransition(void *arg)
{
    (void) arg;
    OSD_Result_t eResult = kOSD_Result_Ok;

    MenuTab_t *const pTab = _Ctx.pMenus[_Ctx.eCurTab];

    if (pTab->Widget.fnOnTransition != NULL)
    {
        eResult = pTab->Widget.fnOnTransition(pTab->Menu);
        if (eResult != kOSD_Result_Ok)
        {
            ESP_LOGE(TAG, "%s OnTransition failed with %d", pTab->Widget.Name, eResult);
        }
    }

    if (pTab->pImgObj != NULL)
    {
        lv_obj_del(pTab->pImgObj);
        pTab->pImgObj = NULL;
    }

    lv_obj_t **Extra[] = {&_Ctx.pBackupTab, &_Ctx.pAudioTab, &_Ctx.pBackupFrameAccent,
                         &_Ctx.pInactiveSystem, &_Ctx.pBackupTitle, &_Ctx.pTitleCover,
                         &_Ctx.pTitleText[0], &_Ctx.pTitleText[1]};
    for (size_t Index = 0; Index < ARRAY_SIZE(Extra); ++Index)
    {
        if (*Extra[Index] != NULL) lv_obj_del(*Extra[Index]);
        *Extra[Index] = NULL;
    }

    return eResult;
}
