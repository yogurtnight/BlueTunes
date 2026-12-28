#include "language.h"

#include "esp_log.h"
#include "lang.h"
#include "lvgl.h"
#include "menu_mgr.h"

LV_IMG_DECLARE(img_arrow_up);
LV_IMG_DECLARE(img_arrow_down);

enum {
    kRows = 5,
    kRowX = 80,
    kRowY = 44,
    kRowHeight = 13,
    kRowW = 58,
    kKeyX = 141,        // the buttons, right of the list
};

static const char *TAG = "Language";

// The order in the menu (what is saved is the Lang_t).
static const uint8_t kOrder[] = {
    kLang_English,
    kLang_Japanese,
    kLang_JapaneseKana,
    kLang_Korean,
    kLang_ChineseSimplified,
    kLang_ChineseTraditional,
    kLang_Portuguese,
    kLang_Tagalog,
    kLang_Spanish,
    kLang_French,
    kLang_German,
    kLang_Italian,
    kLang_Swedish,
    kLang_Polish,
    kLang_Ukrainian,
    kLang_Russian,
    kLang_Greek,
};
_Static_assert(sizeof(kOrder) == kNumLangs, "every language belongs in the menu");

static struct {
    lv_obj_t *pRows[kRows];
    lv_obj_t *pKeys[2];
    lv_obj_t *pArrows[2];
} Ctx;

static int PlaceOf(Lang_t Lang)
{
    int k = 0;
    while (k < kNumLangs - 1 && kOrder[k] != Lang) ++k;
    return k;
}

OSD_Result_t Language_Draw(void *pArg)
{
    if (pArg == NULL) return kOSD_Result_Err_NullDataPtr;
    lv_obj_t *const pScreen = pArg;
    if (Ctx.pRows[0] != NULL) return kOSD_Result_Ok;    // choosing one makes the page anew

    const int Now = PlaceOf(Lang_Get());
    int First = Now - kRows / 2;
    if (First > kNumLangs - kRows) First = kNumLangs - kRows;
    if (First < 0) First = 0;
    for (int Row = 0; Row < kRows; ++Row)
    {
        lv_obj_t *const pLabel = lv_label_create(pScreen);
        lv_obj_add_style(pLabel, First + Row == Now ? OSD_GetStyleTextWhite() : OSD_GetStyleTextGrey(), 0);
        lv_obj_set_pos(pLabel, kRowX, kRowY + Row * kRowHeight);
        lv_obj_set_width(pLabel, kRowW);
        lv_label_set_long_mode(pLabel, LV_LABEL_LONG_CLIP);     // (static text: no DOT)
        lv_label_set_text_static(pLabel, Lang_Name((Lang_t)kOrder[First + Row]));
        Ctx.pRows[Row] = pLabel;
    }
    for (int k = 0; k < 2; ++k)
    {
        lv_obj_t *const pKey = lv_label_create(pScreen);
        lv_obj_add_style(pKey, OSD_GetStyleTextGrey(), 0);
        lv_obj_set_pos(pKey, kKeyX, k == 0 ? kRowY : kRowY + (kRows - 1) * kRowHeight);
        lv_label_set_text_static(pKey, k == 0 ? "B" : "A");
        Ctx.pKeys[k] = pKey;
        lv_obj_t *const pArrow = lv_img_create(pScreen);
        lv_img_set_src(pArrow, k == 0 ? &img_arrow_up : &img_arrow_down);
        lv_obj_set_pos(pArrow, kKeyX, k == 0 ? kRowY + 11 : kRowY + (kRows - 1) * kRowHeight - 7);
        Ctx.pArrows[k] = pArrow;
    }
    return kOSD_Result_Ok;
}

OSD_Result_t Language_OnButton(const Button_t Button, const ButtonState_t State, void *pArg)
{
    (void)pArg;
    if (State != kButtonState_Pressed || (Button != kButton_A && Button != kButton_B)) return kOSD_Result_Ok;
    const Lang_t New = (Lang_t)kOrder[(PlaceOf(Lang_Get()) + (Button == kButton_A ? 1 : kNumLangs - 1)) % kNumLangs];
    OSD_SetLanguage(New);
    OSD_Result_t Result = Settings_Update(kSettingKey_Language, New);
    if (Result == kOSD_Result_Ok) Result = Settings_Commit();
    if (Result != kOSD_Result_Ok) ESP_LOGE(TAG, "Language save failed: %d", Result);
    MenuMgr_Refresh();      // everything on screen, in the new language
    return kOSD_Result_Ok;
}

OSD_Result_t Language_OnTransition(void *pArg)
{
    (void)pArg;
    lv_obj_t **const pObjects = (lv_obj_t **)&Ctx;
    for (size_t k = 0; k < sizeof(Ctx) / sizeof(lv_obj_t *); ++k)
    {
        if (pObjects[k] != NULL) lv_obj_del(pObjects[k]);
        pObjects[k] = NULL;
    }
    return kOSD_Result_Ok;
}

OSD_Result_t Language_ApplySetting(SettingValue_t const *const pValue)
{
    if (pValue == NULL) return kOSD_Result_Err_NullDataPtr;
    if (pValue->eType != kSettingDataType_U8) return kOSD_Result_Err_UnexpectedSettingDataType;
    OSD_SetLanguage(pValue->U8 < kNumLangs ? (Lang_t)pValue->U8 : kLang_English);
    return kOSD_Result_Ok;
}
