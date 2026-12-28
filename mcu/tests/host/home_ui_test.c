// HOME screen: PLAY IN GB MODE shows only when the FPGA can do it, and
// starts the cartridge that way.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "home_ui.h"
#include "osd_shared.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static lv_color_t Frame[160 * 144];
static void Flush(lv_disp_drv_t *pDrv, const lv_area_t *pArea, lv_color_t *pColors) {
    for (int y = pArea->y1; y <= pArea->y2; ++y)
        for (int x = pArea->x1; x <= pArea->x2; ++x) Frame[y * 160 + x] = *pColors++;
    lv_disp_flush_ready(pDrv);
}
static void Snapshot(const char *Name) {
    lv_refr_now(NULL);
    const char *Dir = getenv("CHROMATIC_TEST_RENDER_DIR");
    if (Dir == NULL) return;
    char Path[512]; snprintf(Path, sizeof(Path), "%s/%s.ppm", Dir, Name);
    FILE *f = fopen(Path, "wb"); assert(f);
    fprintf(f, "P6\n160 144\n255\n");
    for (int i = 0; i < 160 * 144; ++i) { const uint32_t c = lv_color_to32(Frame[i]); fputc((c >> 16) & 255, f); fputc((c >> 8) & 255, f); fputc(c & 255, f); }
    fclose(f);
}
static lv_obj_t *Text(lv_obj_t *pObj, const char *Value) {
    if (lv_obj_check_type(pObj, &lv_label_class) && !lv_obj_has_flag(pObj, LV_OBJ_FLAG_HIDDEN) &&
        strcmp(lv_label_get_text(pObj), Value) == 0) return pObj;
    for (uint32_t i = 0; i < lv_obj_get_child_cnt(pObj); ++i) { lv_obj_t *p = Text(lv_obj_get_child(pObj, i), Value); if (p) return p; }
    return NULL;
}

bool OSD_IsVisible(void) { return true; }
static TickType_t Ticks;
TickType_t xTaskGetTickCount(void) { return Ticks += 1; }

static bool CanGb;
static int Plays, GbPlays;
static bool IsHeld = true;
static bool Held(void) { return IsHeld; }
static void Play(void) { ++Plays; }
static void PlayGb(void) { ++GbPlays; }
static bool CanPlayGb(void) { return CanGb; }
static bool BootMenu = true;
static bool GetBoot(void) { return BootMenu; }
static void SetBoot(bool On) { BootMenu = On; }
static void Reopen(void) {}

int main(void) {
    lv_init(); OSD_Common_Init();
    static lv_disp_draw_buf_t Buf; static lv_color_t Draw[160 * 144];
    lv_disp_draw_buf_init(&Buf, Draw, NULL, 160 * 144);
    static lv_disp_drv_t Drv; lv_disp_drv_init(&Drv);
    Drv.hor_res = 160; Drv.ver_res = 144; Drv.draw_buf = &Buf; Drv.flush_cb = Flush;
    lv_disp_drv_register(&Drv);
    lv_obj_t *Screen = lv_scr_act();
    static const HomeUIBackend_t B = { .IsGameHeld = Held, .PlayCartridge = Play, .PlayCartridgeGbMode = PlayGb,
                                       .CanPlayGbMode = CanPlayGb, .GetBootMenu = GetBoot, .SetBootMenu = SetBoot,
                                       .ReopenMenu = Reopen };
    HomeUI_RegisterBackend(&B);
    bool Entered; HomeUIGo_t Go;

    // FPGA without it: the row isn't there, DOWN goes straight to SD GAMES.
    assert(HomeUI_Update(Screen, lv_color_hex(0xff3399), &Entered, &Go) && Entered);
    assert(Text(Screen, "Play Cartridge") && !Text(Screen, "Play in GB Mode"));
    HomeUI_OnButton(kButton_Down, kButtonState_Pressed);
    assert(HomeUI_OnButton(kButton_A, kButtonState_Pressed) == kHomeUI_GoSdGames);

    // FPGA 18.41: the row is there, below PLAY CARTRIDGE (HOME again after a game).
    CanGb = true;
    IsHeld = false; HomeUI_Update(Screen, lv_color_hex(0xff3399), &Entered, &Go); IsHeld = true;
    assert(HomeUI_Update(Screen, lv_color_hex(0xff3399), &Entered, &Go));
    assert(Text(Screen, "Play in GB Mode") && Text(Screen, "Boot Menu: On"));
    HomeUI_OnButton(kButton_Up, kButtonState_Pressed);          // wraps to BOOT MENU
    HomeUI_OnButton(kButton_Down, kButtonState_Pressed);        // PLAY CARTRIDGE
    HomeUI_OnButton(kButton_Down, kButtonState_Pressed);        // PLAY IN GB MODE
    HomeUI_Update(Screen, lv_color_hex(0xff3399), &Entered, &Go);
    Snapshot("home-gb-mode");
    assert(HomeUI_OnButton(kButton_A, kButtonState_Pressed) == kHomeUI_GoNowhere);
    assert(GbPlays == 1 && Plays == 0);
    puts("PASS: HOME (PLAY IN GB MODE only when the FPGA can; starts the cartridge in GB mode)");
    return 0;
}
