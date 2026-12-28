// The Language page: its order, going around, and what is saved.
#include "language.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lang.h"
#include "lvgl.h"
#include "menu_mgr.h"

static int Saved = -1, Commits;
OSD_Result_t Settings_Update(SettingKey_t Key, uint32_t Value) { assert(Key == kSettingKey_Language); Saved = (int)Value; return kOSD_Result_Ok; }
OSD_Result_t Settings_Commit(void) { ++Commits; return kOSD_Result_Ok; }
void MenuMgr_Refresh(void) { Language_OnTransition(NULL); }

static lv_color_t Frame[160 * 144], Buffer[160 * 144];
static void Flush(lv_disp_drv_t *pDrv, const lv_area_t *pArea, lv_color_t *pPixels)
{
    for (int y = pArea->y1; y <= pArea->y2; ++y)
        for (int x = pArea->x1; x <= pArea->x2; ++x) Frame[y * 160 + x] = *pPixels++;
    lv_disp_flush_ready(pDrv);
}
static void Snapshot(int Number)
{
    lv_refr_now(NULL);
    const char *Dir = getenv("CHROMATIC_TEST_RENDER_DIR");
    if (Dir == NULL) return;
    char Path[512];
    snprintf(Path, sizeof(Path), "%s/language-%02d.ppm", Dir, Number);
    FILE *pFile = fopen(Path, "wb");
    assert(pFile);
    fprintf(pFile, "P6\n160 144\n255\n");
    for (size_t i = 0; i < 160 * 144; ++i)
    {
        lv_color32_t c = { .full = lv_color_to32(Frame[i]) };
        const unsigned char RGB[] = {c.ch.red, c.ch.green, c.ch.blue};
        fwrite(RGB, 1, 3, pFile);
    }
    fclose(pFile);
}

// As Sam ordered them, with the numbers they have always been saved by.
static const struct { const char *pName; int Number; } kWant[] = {
    {"English", 0}, {"日本語", 10}, {"にほんご", 11}, {"한국어", 12}, {"简体中文", 15}, {"繁體中文", 16},
    {"Português", 2}, {"Tagalog", 8}, {"Español", 1}, {"Français", 3}, {"Deutsch", 4}, {"Italiano", 5},
    {"Svenska", 6}, {"Polski", 7}, {"Українська", 9}, {"Русский", 13}, {"Ελληνικά", 14},
};
enum { kCount = sizeof(kWant) / sizeof(kWant[0]) };

// The rows shown follow each other in that order, with the chosen one white.
static void CheckRows(lv_obj_t *pScreen, int Chosen)
{
    int Rows = 0, First = -1, White = 0;
    for (uint32_t k = 0; k < lv_obj_get_child_cnt(pScreen); ++k)
    {
        lv_obj_t *pObj = lv_obj_get_child(pScreen, (int32_t)k);
        if (!lv_obj_check_type(pObj, &lv_label_class)) continue;
        for (int n = 0; n < kCount; ++n)
        {
            if (strcmp(lv_label_get_text(pObj), kWant[n].pName) != 0) continue;
            if (Rows == 0) First = n;
            assert(n == First + Rows);
            ++Rows;
            const bool IsWhite = lv_obj_get_style_text_color(pObj, 0).full == lv_color_white().full;
            assert(IsWhite == (n == Chosen));
            White += IsWhite;
        }
    }
    assert(Rows == 5 && White == 1);
}

int main(void)
{
    lv_init();
    OSD_Common_Init();
    static lv_disp_draw_buf_t DrawBuffer;
    lv_disp_draw_buf_init(&DrawBuffer, Buffer, NULL, 160 * 144);
    static lv_disp_drv_t Driver;
    lv_disp_drv_init(&Driver);
    Driver.hor_res = 160; Driver.ver_res = 144; Driver.draw_buf = &DrawBuffer; Driver.flush_cb = Flush;
    lv_disp_drv_register(&Driver);
    lv_obj_t *pScreen = lv_scr_act();
    lv_obj_set_style_bg_color(pScreen, lv_color_black(), 0);

    assert(kCount == kNumLangs);
    // A language saved by an older version is still the same one.
    for (int n = 0; n < kCount; ++n)
    {
        const SettingValue_t Value = { .eType = kSettingDataType_U8, .U8 = (uint8_t)kWant[n].Number };
        assert(Language_ApplySetting(&Value) == kOSD_Result_Ok && strcmp(Lang_Name(Lang_Get()), kWant[n].pName) == 0);
    }
    const SettingValue_t Unknown = { .eType = kSettingDataType_U8, .U8 = 200 };
    assert(Language_ApplySetting(&Unknown) == kOSD_Result_Ok && Lang_Get() == kLang_English);

    // A goes down the list and around, B up.
    Language_Draw(pScreen);
    CheckRows(pScreen, 0);
    Snapshot(0);
    for (int n = 1; n <= kCount; ++n)
    {
        Language_OnButton(kButton_A, kButtonState_Pressed, NULL);
        Language_Draw(pScreen);
        CheckRows(pScreen, n % kCount);
        assert(Saved == kWant[n % kCount].Number && Commits == n);
        Snapshot(n % kCount);
    }
    for (int n = kCount - 1; n >= 0; --n)
    {
        Language_OnButton(kButton_B, kButtonState_Pressed, NULL);
        Language_Draw(pScreen);
        CheckRows(pScreen, n);
        assert(Saved == kWant[n].Number);
    }
    Language_OnTransition(NULL);
    assert(lv_obj_get_child_cnt(pScreen) == 0);
    puts("PASS: language order, saved languages");
    return 0;
}
