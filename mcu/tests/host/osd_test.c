#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "about.h"
#include "extras.h"
#include "nvs.h"
#include "bluetunes_version.h"
#include "tab_shared.h"
#include "lvgl.h"
#include "menu_mgr.h"
#include "rom_browser_ui.h"
#include "cart_backup_ui.h"
#include "pc_backup_mode.h"
#include "fw.h"
#include "home_ui.h"
#include "audio_ui.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* HOME and MUSIC MODE hooks in menu_mgr: not part of this test. */
bool HomeUI_Update(lv_obj_t *pScreen, lv_color_t Accent, bool *pEntered, HomeUIGo_t *pGo) { (void)pScreen; (void)Accent; (void)pGo; *pEntered = false; return false; }
bool HomeUI_IsActive(void) { return false; }
HomeUIGo_t HomeUI_OnButton(Button_t Button, ButtonState_t State) { (void)Button; (void)State; return kHomeUI_GoNowhere; }
void AudioUI_OpenMusicMode(void) {}
// The saved high score of Bricks
static uint16_t SavedScore;
esp_err_t nvs_open(const char *a, int b, nvs_handle_t *c) { (void)a; (void)b; *c = 1; return ESP_OK; }
void nvs_close(nvs_handle_t h) { (void)h; }
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }
esp_err_t nvs_get_u16(nvs_handle_t h, const char *k, uint16_t *p) { (void)h; assert(strcmp(k, "bricks") == 0); *p = SavedScore; return ESP_OK; }
esp_err_t nvs_set_u16(nvs_handle_t h, const char *k, uint16_t v) { (void)h; assert(strcmp(k, "bricks") == 0); SavedScore = v; return ESP_OK; }
void Brightness_SetScreenOff(bool Off) { (void)Off; }
/* Extras: see extras_test. */
const AudioUIBackend_t *AudioUI_GetBackend(void) { return NULL; }
void OSD_SetFast(bool Fast) { (void)Fast; }

LV_IMG_DECLARE(menu_system);
static const char *Names[] = {"Bomberman", "Kirby", "Links_Awakening_DX_An_Extra_Long_Backup_Name", "Mario", "Pokemon_Crystal", "Pokemon_Gold", "Zelda_An_Extra_Long_Backup_Filename_For_Scrolling"};
static size_t Count = 7;
static int Opens, Closes, Starts;
static esp_err_t OpenResult, StartResult;
static bool CompleteImmediately;
static bool FolderFixture;
static unsigned Depth;
static PCBackupModeState_t PCMode;
PCBackupModeState_t PCBackupMode_GetState(void) { return PCMode; }
static unsigned BackupStarts;
static esp_err_t BackupStart(void) { ++BackupStarts; return ESP_OK; }
static char StartedName[80];
/* A game runs: "Exit Game" on top. Changes under an open list. */
static bool GameRuns, ExitRow;
static bool UpdateRows(size_t *pCount, size_t *pSelected) {
    if (ExitRow == GameRuns) return false;
    if (GameRuns) { if (Count > 0 && OpenResult == ESP_OK) ++*pSelected; } else if (*pSelected > 0) --*pSelected;
    ExitRow = GameRuns; *pCount = (OpenResult == ESP_OK ? Count : 0) + ExitRow; return true;
}
static esp_err_t Open(size_t *pCount) { ++Opens; ExitRow = GameRuns; *pCount = FolderFixture ? (Depth == 2 ? 0 : 2) : (OpenResult == ESP_OK ? Count : 0) + ExitRow; return OpenResult; }
static const char *NameAt(size_t Index) {
    if (FolderFixture) {
        assert(Depth < 2 && Index < 2);
        return Depth == 0 ? (Index == 0 ? "Bomberman" : "Japan.v1")
                          : (Index == 0 ? "Empty.folder" : "Pokemon");
    }
    if (ExitRow) { if (Index == 0) return "Exit Game"; --Index; }
    assert(Index < Count); return Names[Index];
}
static bool IsDirectory(size_t Index) { return FolderFixture && Index == (Depth == 0 ? 1 : 0); }
static bool AtRoot(void) { return Depth == 0; }
static esp_err_t Enter(size_t Index, size_t *pCount, size_t *pSelected) {
    (void)pSelected;
    assert(IsDirectory(Index)); ++Depth; return Open(pCount);
}
static esp_err_t Parent(size_t *pCount, size_t *pSelected) {
    assert(Depth > 0); --Depth; *pSelected = Depth == 0 ? 1 : 0; return Open(pCount);
}
static void Close(void) { ++Closes; Depth = 0; }
static bool GbModeAt(size_t Index) { return !FolderFixture && Index == 3 + (size_t)ExitRow; }
static int GbToggles; static size_t GbToggledIndex;
static bool ColorOnlyFixture;
static RomGbMode_t ToggleGbMode(size_t Index, bool Force) {
    ++GbToggles; GbToggledIndex = Index;
    return !ColorOnlyFixture ? kRomGbMode_On : Force ? kRomGbMode_Forced : kRomGbMode_ColorOnly;
}
/* SELECT is read from the held buttons (the GB MODE switch). */
static uint16_t HeldButtons;
uint16_t Button_GetHeld(void) { return HeldButtons; }
bool OSD_IsVisible(void) { return true; }
static TickType_t Ticks;
TickType_t xTaskGetTickCount(void) { return Ticks += 1; }
static esp_err_t Start(size_t Index) {
    ++Starts; snprintf(StartedName, sizeof(StartedName), "%s", NameAt(Index));
    if (CompleteImmediately) assert(RomBrowserUI_SetComplete());
    return StartResult;
}
static lv_obj_t *Text(lv_obj_t *pObj, const char *Value) {
    if (lv_obj_check_type(pObj, &lv_label_class) && strcmp(lv_label_get_text(pObj), Value) == 0) return pObj;
    for (uint32_t i = 0; i < lv_obj_get_child_cnt(pObj); ++i) {
        lv_obj_t *pFound = Text(lv_obj_get_child(pObj, i), Value);
        if (pFound != NULL) return pFound;
    }
    return NULL;
}
/* On the screen, not only in a hidden row. */
static bool Shown(lv_obj_t *pObj, const char *Value) {
    lv_obj_t *pFound = Text(pObj, Value);
    return pFound != NULL && !lv_obj_has_flag(pFound, LV_OBJ_FLAG_HIDDEN);
}
static lv_color_t Frame[160 * 144], Buffer[160 * 144];
static void Flush(lv_disp_drv_t *pDrv, const lv_area_t *pArea, lv_color_t *pPixels) {
    for (int y = pArea->y1; y <= pArea->y2; ++y)
        for (int x = pArea->x1; x <= pArea->x2; ++x)
            Frame[y * 160 + x] = *pPixels++;
    lv_disp_flush_ready(pDrv);
}
static void Snapshot(const char *Name) {
    lv_refr_now(NULL);
    const char *Dir = getenv("CHROMATIC_TEST_RENDER_DIR");
    if (Dir == NULL) return;
    char Path[512]; snprintf(Path, sizeof(Path), "%s/%s.ppm", Dir, Name);
    FILE *pFile = fopen(Path, "wb"); assert(pFile);
    fprintf(pFile, "P6\n160 144\n255\n");
    for (size_t i = 0; i < 160 * 144; ++i) {
        lv_color32_t c = { .full = lv_color_to32(Frame[i]) };
        const unsigned char RGB[] = {c.ch.red, c.ch.green, c.ch.blue};
        fwrite(RGB, 1, 3, pFile);
    }
    fclose(pFile);
}
/* The SYSTEM list as in osd_default.c, with the most items it can have. */
static TabCollection_t SystemList;
static TabItem_t SystemItems[7] = {
    { .Widget = { .Name = "Firmware", .fnDraw = Firmware_Draw, .fnOnTransition = Firmware_OnTransition, .fnOnButton = Firmware_OnButton } },
    { .Widget = { .Name = "Player #" } }, { .Widget = { .Name = "Cart Backup" } }, { .Widget = { .Name = "C. Magician" } }, { .Widget = { .Name = "Serial #" } },
    { .Widget = { .Name = "Extras", .fnDraw = Extras_Draw, .fnOnButton = Extras_OnButton, .fnOnTransition = Extras_OnTransition } },
    { .Widget = { .Name = "About", .fnDraw = About_Draw, .fnOnButton = About_OnButton, .fnOnTransition = About_OnTransition } },
};
static const char *LongestText(lv_obj_t *pObj) {
    const char *pLongest = lv_obj_check_type(pObj, &lv_label_class) ? lv_label_get_text(pObj) : "";
    for (uint32_t i = 0; i < lv_obj_get_child_cnt(pObj); ++i) {
        const char *pText = LongestText(lv_obj_get_child(pObj, i));
        if (strlen(pText) > strlen(pLongest)) pLongest = pText;
    }
    return pLongest;
}
/* Seven items: the list scrolls. */
static void TestExtras(OSD_Widget_t *pMenu, lv_obj_t *Screen) {
    MenuMgr_SelectTab(kTabID_System); pMenu->fnDraw(Screen);
    const uint32_t Before = lv_obj_get_child_cnt(Screen);
    for (int k = 0; k < 7; ++k) {
        lv_obj_t *pRow = Text(Screen, SystemItems[k].Widget.Name);
        assert(pRow && lv_obj_has_flag(pRow, LV_OBJ_FLAG_HIDDEN) == (k == 6));
    }
    for (int k = 0; k < 5; ++k) { pMenu->fnOnButton(kButton_Down, kButtonState_Pressed, NULL); pMenu->fnDraw(Screen); }
    assert(!Shown(Screen, "About") && Shown(Screen, "Firmware") && Shown(Screen, "A: Open"));
    Snapshot("system-extras");
    pMenu->fnOnButton(kButton_Down, kButtonState_Pressed, NULL); pMenu->fnDraw(Screen);
    assert(Shown(Screen, "About") && !Shown(Screen, "Firmware") && Shown(Screen, "A: Credits"));
    for (int k = 0; k < 5; ++k) { pMenu->fnOnButton(kButton_Up, kButtonState_Pressed, NULL); pMenu->fnDraw(Screen); }
    assert(Shown(Screen, "About") && !Shown(Screen, "Firmware"));
    pMenu->fnOnButton(kButton_Up, kButtonState_Pressed, NULL); pMenu->fnDraw(Screen);
    assert(!Shown(Screen, "About") && Shown(Screen, "Firmware") && lv_obj_get_child_cnt(Screen) == Before);
    pMenu->fnOnButton(kButton_Up, kButtonState_Pressed, NULL); pMenu->fnOnButton(kButton_Up, kButtonState_Pressed, NULL); pMenu->fnDraw(Screen);
    for (int Lang = 0; Lang < kNumLangs; ++Lang) {
        OSD_SetLanguage(Lang); MenuMgr_Refresh(); pMenu->fnDraw(Screen);
        char Name[30]; snprintf(Name, sizeof(Name), "sys-extras-%02d", Lang); Snapshot(Name);
    }
    OSD_SetLanguage(kLang_English); MenuMgr_Refresh(); pMenu->fnDraw(Screen);
    for (int Round = 0; Round < 3; ++Round) {
        pMenu->fnOnButton(kButton_A, kButtonState_Pressed, NULL); pMenu->fnDraw(Screen);
        assert(!Text(Screen, "Firmware") && Shown(Screen, "Games") && Shown(Screen, "Applications")); Snapshot("menu-extras");
        pMenu->fnOnButton(kButton_A, kButtonState_Pressed, NULL); pMenu->fnDraw(Screen);
        pMenu->fnOnButton(kButton_Down, kButtonState_Pressed, NULL);
        pMenu->fnOnButton(kButton_A, kButtonState_Pressed, NULL); pMenu->fnDraw(Screen);
        pMenu->fnOnButton(kButton_Left, kButtonState_Pressed, NULL); pMenu->fnDraw(Screen);     /* the level, not another tab */
        assert(!Text(Screen, "Firmware") && !Text(Screen, "Games")); Snapshot("menu-pingpong");
        if (Round == 2) { MenuMgr_SelectTab(kTabID_System); pMenu->fnDraw(Screen); }
        else for (int k = 0; k < 3; ++k) { pMenu->fnOnButton(kButton_B, kButtonState_Pressed, NULL); pMenu->fnDraw(Screen); }
        assert(Shown(Screen, "Extras") && !Text(Screen, "Games"));
    }
    pMenu->fnOnButton(kButton_Down, kButtonState_Pressed, NULL); pMenu->fnOnButton(kButton_Down, kButtonState_Pressed, NULL); pMenu->fnDraw(Screen);
    MenuMgr_SelectTab(kTabID_Backups);
}
static void TestAbout(OSD_Widget_t *pMenu, lv_obj_t *Screen) {
    MenuMgr_SelectTab(kTabID_System); pMenu->fnDraw(Screen);
    Snapshot("system-firmware");
    assert(Text(Screen, "BlueTunes:") && Text(Screen, BLUETUNES_VERSION));
    const uint32_t Before = lv_obj_get_child_cnt(Screen);
    pMenu->fnOnButton(kButton_Up, kButtonState_Pressed, NULL); pMenu->fnDraw(Screen);
    assert(Text(Screen, "A: Credits") && !Text(Screen, "CM:"));
    Snapshot("system-about");
    for (int Round = 0; Round < 3; ++Round) {
        pMenu->fnOnButton(kButton_A, kButtonState_Pressed, NULL); pMenu->fnDraw(Screen);
        assert(!Text(Screen, "Firmware") && !Text(Screen, "A: Credits"));
        Snapshot("credits-1");
        pMenu->fnOnButton(kButton_Left, kButtonState_Pressed, NULL);       /* stays here */
        pMenu->fnOnButton(kButton_Up, kButtonState_Pressed, NULL); pMenu->fnDraw(Screen);
        assert(!Text(Screen, "Firmware"));
        for (int k = 0, Page = 2; k < 90; ++k) {
            pMenu->fnOnButton(kButton_Down, kButtonState_Pressed, NULL); pMenu->fnDraw(Screen);
            if (k % 5 == 4 && Round == 0) { char Name[20]; snprintf(Name, sizeof(Name), "credits-%d", Page++); Snapshot(Name); }
        }
        HeldButtons = 1u << kButton_Up;                                     /* held: all the way back */
        pMenu->fnOnButton(kButton_Up, kButtonState_Pressed, NULL);
        for (int k = 0; k < 1000; ++k) pMenu->fnDraw(Screen);
        HeldButtons = 0;
        pMenu->fnOnButton(kButton_B, kButtonState_Pressed, NULL); pMenu->fnDraw(Screen);
        assert(Text(Screen, "Firmware") && Text(Screen, "A: Credits"));
    }
    pMenu->fnOnButton(kButton_A, kButtonState_Pressed, NULL); pMenu->fnDraw(Screen);
    MenuMgr_SelectTab(kTabID_System); pMenu->fnDraw(Screen);              /* the menu closed meanwhile */
    assert(Text(Screen, "Firmware"));
    for (int Lang = 0; Lang < kNumLangs; ++Lang) {
        OSD_SetLanguage(Lang); MenuMgr_Refresh(); pMenu->fnDraw(Screen);
        char Name[30]; snprintf(Name, sizeof(Name), "about-%02d", Lang); Snapshot(Name);
        pMenu->fnOnButton(kButton_A, kButtonState_Pressed, NULL);
        for (int k = 0; k < 13; ++k) { pMenu->fnOnButton(kButton_Down, kButtonState_Pressed, NULL); pMenu->fnDraw(Screen); }
        snprintf(Name, sizeof(Name), "about-gpl-%02d", Lang); Snapshot(Name);
        const char *pCredits = LongestText(Screen);                         /* complete, down to the last line */
        static const char kEnd[] = "Dedicated to the memory of Fat Nucky, the cat who started it all.";
        assert(strlen(pCredits) > sizeof(kEnd) && strcmp(pCredits + strlen(pCredits) - strlen(kEnd), kEnd) == 0);
        printf("credits %d: %u bytes\n", Lang, (unsigned)strlen(pCredits));
        for (int k = 0; k < 120; ++k) { pMenu->fnOnButton(kButton_Down, kButtonState_Pressed, NULL); pMenu->fnDraw(Screen); }
        snprintf(Name, sizeof(Name), "about-end-%02d", Lang); Snapshot(Name);
        pMenu->fnOnButton(kButton_B, kButtonState_Pressed, NULL);
    }
    OSD_SetLanguage(kLang_English); MenuMgr_Refresh();
    pMenu->fnOnButton(kButton_Down, kButtonState_Pressed, NULL); pMenu->fnDraw(Screen);
    assert(lv_obj_get_child_cnt(Screen) == Before && Text(Screen, "CM:"));
    MenuMgr_SelectTab(kTabID_Backups);
}
static void CheckRowHeights(lv_obj_t *pObj, unsigned *pCount) {
    if (lv_obj_check_type(pObj, &lv_label_class) &&
        !lv_obj_has_flag(pObj, LV_OBJ_FLAG_HIDDEN) && lv_obj_get_width(pObj) == 126) {
        assert(lv_obj_get_height(pObj) == 12);     /* name rows: name font lines */
        ++*pCount;
    }
    for (uint32_t i = 0; i < lv_obj_get_child_cnt(pObj); ++i)
        CheckRowHeights(lv_obj_get_child(pObj, i), pCount);
}
static void CheckRows(lv_obj_t *Screen) {
    lv_obj_update_layout(Screen);
    unsigned Count = 0; CheckRowHeights(Screen, &Count); assert(Count == 5);
}

int main(void) {
    lv_init(); OSD_Common_Init(); Firmware_Initialize();
    static lv_disp_draw_buf_t DrawBuffer;
    lv_disp_draw_buf_init(&DrawBuffer, Buffer, NULL, 160 * 144);
    static lv_disp_drv_t Driver; lv_disp_drv_init(&Driver);
    Driver.hor_res = 160; Driver.ver_res = 144; Driver.draw_buf = &DrawBuffer; Driver.flush_cb = Flush;
    lv_disp_drv_register(&Driver);
    lv_obj_t *Screen = lv_scr_act();
    lv_obj_set_style_bg_color(Screen, lv_color_hex(0x111111), 0);
    const RomBrowserDataSource_t Source = {
        .Open = Open, .NameAt = NameAt, .Close = Close, .Start = Start, .UpdateRows = UpdateRows,
        .IsDirectory = IsDirectory, .Enter = Enter, .Parent = Parent, .AtRoot = AtRoot,
        .GbModeAt = GbModeAt, .ToggleGbMode = ToggleGbMode,
    };
    RomBrowserUI_RegisterDataSource(&Source);
    OSD_Widget_t Menu = { .Name = "test" };
    assert(MenuMgr_Initialize(&Menu, Screen) == kOSD_Result_Ok);
    for (int i = 0; i < kNumTabIDs; ++i) {
        MenuTab_t *pTab = calloc(1, sizeof(*pTab));
        const MenuTab_t Template = { .pImageDesc = &menu_system };
        memcpy(pTab, &Template, sizeof(*pTab));
        pTab->Accent = lv_color_hex(0xff3399);
        if (i == kTabID_System) {
            sys_dlist_init(&SystemList.WidgetList);
            for (int k = 0; k < 7; ++k) Tab_AddItem(&SystemList, &SystemItems[k], Screen);
            MenuTab_t System = { .pImageDesc = &menu_system, .Menu = &SystemList, .fnClaimedButtons = Extras_ClaimedButtons };
            memcpy(pTab, &System, sizeof(*pTab));
            pTab->Accent = lv_color_hex(0xff3399);
            pTab->Widget.fnDraw = Extras_DrawTab;
            pTab->Widget.fnOnTransition = Extras_OnTabTransition;
            pTab->Widget.fnOnButton = Extras_OnTabButton;
        }
        if (i == kTabID_Backups) {
            pTab->Accent = lv_color_hex(0x66ff66);
            pTab->Widget.fnDraw = RomBrowserUI_Draw;
            pTab->Widget.fnOnTransition = RomBrowserUI_OnTransition;
            pTab->Widget.fnOnButton = RomBrowserUI_OnButton;
        }
        assert(MenuMgr_AddTab(i, pTab) == kOSD_Result_Ok);
    }
    TestAbout(&Menu, Screen);
    TestExtras(&Menu, Screen);
    MenuMgr_SelectTab(kTabID_First);
    for (int i = 0; i < kTabID_Backups; ++i)
        Menu.fnOnButton(kButton_Right, kButtonState_Pressed, NULL);
    PCMode = kPCBackupModeState_On;
    assert(Menu.fnDraw(Screen) == kOSD_Result_Ok);
    assert(Opens == 0 && Starts == 0);
    assert(Text(Screen, "Disable C. Magician\nin system settings"));
    Menu.fnOnButton(kButton_A, kButtonState_Pressed, NULL);
    assert(Opens == 0 && Starts == 0);
    PCMode = kPCBackupModeState_Off;
    assert(Menu.fnDraw(Screen) == kOSD_Result_Ok);
    assert(Opens == 1 && Starts == 0);
    assert(Text(Screen, "1/7"));
    Snapshot("backups");
    CheckRows(Screen);
    assert(Text(Screen, "Bomberman") && Text(Screen, "Pokemon Crystal"));
    assert(Text(Screen, "(GB) Mario") && Text(Screen, "SELECT: GB mode"));   /* GAME BOY MODE */
    HeldButtons = 1u << kButton_Select; Menu.fnDraw(Screen);
    assert(GbToggles == 0);                                 /* on letting go, not on press */
    HeldButtons = 0; Menu.fnDraw(Screen);
    assert(GbToggles == 1 && GbToggledIndex == 0 && Text(Screen, "GB mode: On"));
    HeldButtons = (1u << kButton_Select) | (1u << kButton_Start); Menu.fnDraw(Screen);
    HeldButtons = 0; Menu.fnDraw(Screen);
    assert(GbToggles == 1);                                 /* not with another button */
    Snapshot("backups-gb-mode");
    /* A color-only game: asks first, SELECT again forces it. */
    ColorOnlyFixture = true;
    HeldButtons = 1u << kButton_Select; Menu.fnDraw(Screen); HeldButtons = 0; Menu.fnDraw(Screen);
    assert(GbToggles == 2 && Text(Screen, "Color only: Force?") && !Text(Screen, "1/7"));
    Snapshot("backups-gb-force");
    HeldButtons = 1u << kButton_Select; Menu.fnDraw(Screen); HeldButtons = 0; Menu.fnDraw(Screen);
    assert(GbToggles == 3 && Text(Screen, "GB mode: Forced"));
    ColorOnlyFixture = false;
    Ticks += 5000; Menu.fnDraw(Screen);                     /* the message goes, the position comes back */
    assert(Text(Screen, "SELECT: GB mode") && Text(Screen, "1/7"));
    Menu.fnDraw(Screen); assert(Opens == 1);
    Menu.fnOnButton(kButton_Up, kButtonState_Pressed, NULL); Menu.fnDraw(Screen);
    assert(Text(Screen, "7/7"));
    lv_obj_t *Long = Text(Screen, "Zelda An Extra Long Backup Filename For Scrolling");
    assert(Long && lv_label_get_long_mode(Long) == LV_LABEL_LONG_SCROLL_CIRCULAR);
    Snapshot("backups-scrolled");
    CheckRows(Screen);
    Menu.fnOnButton(kButton_Down, kButtonState_Pressed, NULL); Menu.fnDraw(Screen);
    assert(Text(Screen, "1/7"));
    CheckRows(Screen);
    Menu.fnOnButton(kButton_Down, kButtonState_Pressed, NULL);
    Menu.fnOnButton(kButton_A, kButtonState_Pressed, NULL);
    assert(Starts == 1 && strcmp(StartedName, "Kirby") == 0);
    RomBrowserUI_SetProgress(1, 2); Menu.fnDraw(Screen);
    assert(Text(Screen, "Loading\nKirby\n50%"));
    Menu.fnOnButton(kButton_Down, kButtonState_Pressed, NULL);
    Menu.fnOnButton(kButton_A, kButtonState_Pressed, NULL); assert(Starts == 1);
    assert(RomBrowserUI_SetComplete()); Menu.fnDraw(Screen);
    assert(Text(Screen, "2/7") && Opens == 2);     /* the list reloads after a game starts */
    CompleteImmediately = true;
    Menu.fnOnButton(kButton_A, kButtonState_Pressed, NULL); Menu.fnDraw(Screen);
    assert(Text(Screen, "2/7")); CompleteImmediately = false;
    Menu.fnOnButton(kButton_A, kButtonState_Pressed, NULL);
    Menu.fnOnButton(kButton_Left, kButtonState_Pressed, NULL); Menu.fnDraw(Screen);
    assert(Closes == 1 && !RomBrowserUI_SetComplete());
    assert(Text(Screen, "1.0.0 (4.2)") && !Text(Screen, "SYSTEM    INFO"));
    Snapshot("firmware");
    Menu.fnOnButton(kButton_A, kButtonState_Pressed, NULL); Menu.fnDraw(Screen);
    assert(Text(Screen, "MCU:") && Text(Screen, "FPGA:"));
    Menu.fnOnButton(kButton_Right, kButtonState_Pressed, NULL); Menu.fnDraw(Screen);
    StartResult = ESP_FAIL;
    Menu.fnOnButton(kButton_A, kButtonState_Pressed, NULL); Menu.fnDraw(Screen);
    assert(Text(Screen, "Could not load\nESP_FAIL"));
    StartResult = ESP_OK; Count = 0;
    Menu.fnOnButton(kButton_A, kButtonState_Pressed, NULL); Menu.fnDraw(Screen);
    assert(Text(Screen, "No backups\non SD card"));
    OpenResult = ESP_FAIL;
    Menu.fnOnButton(kButton_A, kButtonState_Pressed, NULL); Menu.fnDraw(Screen);
    assert(Text(Screen, "Could not read SD card"));
    OpenResult = ESP_ERR_NOT_FOUND;
    Menu.fnOnButton(kButton_A, kButtonState_Pressed, NULL); Menu.fnDraw(Screen);
    assert(Text(Screen, "No SD card installed"));
    OpenResult = ESP_ERR_TIMEOUT;
    Menu.fnOnButton(kButton_A, kButtonState_Pressed, NULL); Menu.fnDraw(Screen);
    assert(Text(Screen, "SD card not responding"));
    OpenResult = ESP_OK; Count = 7;
    Menu.fnOnButton(kButton_A, kButtonState_Pressed, NULL); Menu.fnDraw(Screen);
    assert(Text(Screen, "1/7"));
    PCMode = kPCBackupModeState_On;
    const int PreviousStarts = Starts;
    Menu.fnDraw(Screen);
    assert(Text(Screen, "Disable C. Magician\nin system settings"));
    Menu.fnOnButton(kButton_A, kButtonState_Pressed, NULL); Menu.fnDraw(Screen);
    assert(Starts == PreviousStarts);
    assert(Text(Screen, "Disable C. Magician\nin system settings"));
    Snapshot("backups-disable-magician");
    PCMode = kPCBackupModeState_Off;
    Menu.fnDraw(Screen);
    assert(Text(Screen, "1/7"));
    /* PLAY CARTRIDGE with the list already read: "Exit Game" appears without
       reading the card again, and the cursor stays on its game. */
    const int OpensBefore = Opens;
    Menu.fnOnButton(kButton_Down, kButtonState_Pressed, NULL); Menu.fnDraw(Screen);
    assert(Text(Screen, "2/7") && !Text(Screen, "Exit Game"));
    GameRuns = true; Menu.fnDraw(Screen);
    assert(Text(Screen, "Exit Game") && Text(Screen, "3/8") && Text(Screen, "(GB) Mario"));
    Snapshot("backups-exit-game");
    Menu.fnOnButton(kButton_A, kButtonState_Pressed, NULL);
    assert(strcmp(StartedName, "Kirby") == 0);
    assert(RomBrowserUI_SetComplete()); Menu.fnDraw(Screen);
    Menu.fnOnButton(kButton_Up, kButtonState_Pressed, NULL);
    Menu.fnOnButton(kButton_Up, kButtonState_Pressed, NULL); Menu.fnDraw(Screen);
    assert(Text(Screen, "1/8"));
    Menu.fnOnButton(kButton_A, kButtonState_Pressed, NULL);
    assert(strcmp(StartedName, "Exit Game") == 0);
    GameRuns = false; assert(RomBrowserUI_SetComplete()); Menu.fnDraw(Screen);
    assert(!Text(Screen, "Exit Game") && Text(Screen, "1/7") && Opens == OpensBefore + 2);
    GameRuns = true; Menu.fnDraw(Screen); GameRuns = false; Menu.fnDraw(Screen);
    assert(!Text(Screen, "Exit Game") && Text(Screen, "1/7") && Opens == OpensBefore + 2);
    /* With no games on the card it's the only entry. */
    Count = 0; Menu.fnOnTransition(NULL); Menu.fnDraw(Screen);
    assert(Text(Screen, "No backups\non SD card"));
    GameRuns = true; Menu.fnDraw(Screen); assert(Text(Screen, "Exit Game") && Text(Screen, "1/1"));
    GameRuns = false; Menu.fnDraw(Screen); assert(Text(Screen, "No backups\non SD card"));
    /* No SD card: "Exit Game" works, the reason is below it. */
    Count = 7; OpenResult = ESP_ERR_NOT_FOUND;
    Menu.fnOnTransition(NULL); Menu.fnDraw(Screen);
    assert(Shown(Screen, "No SD card installed") && !Shown(Screen, "Exit Game") && Shown(Screen, "A: Refresh"));
    GameRuns = true; Menu.fnDraw(Screen);
    assert(Shown(Screen, "No SD card installed") && Shown(Screen, "Exit Game") && Shown(Screen, "B: Refresh") && !Shown(Screen, "1/1"));
    Snapshot("backups-no-card");
    Menu.fnOnButton(kButton_Down, kButtonState_Pressed, NULL);
    Menu.fnOnButton(kButton_A, kButtonState_Pressed, NULL);
    assert(strcmp(StartedName, "Exit Game") == 0);
    RomBrowserUI_SetError(ESP_FAIL); GameRuns = false; Menu.fnDraw(Screen);     /* it failed: the reason stays */
    assert(Shown(Screen, "Could not load\nESP_FAIL"));
    GameRuns = true; Menu.fnOnButton(kButton_A, kButtonState_Pressed, NULL); Menu.fnDraw(Screen);
    assert(Shown(Screen, "Exit Game") && Shown(Screen, "No SD card installed"));
    GameRuns = false; Menu.fnDraw(Screen);
    assert(!Shown(Screen, "Exit Game") && Shown(Screen, "No SD card installed") && Shown(Screen, "A: Refresh"));
    GameRuns = true; Menu.fnDraw(Screen);
    OpenResult = ESP_OK;                                    /* a card: B reads it */
    Menu.fnOnButton(kButton_B, kButtonState_Pressed, NULL); Menu.fnDraw(Screen);
    assert(Shown(Screen, "Exit Game") && Shown(Screen, "1/8") && Shown(Screen, "Bomberman"));
    GameRuns = false; Menu.fnDraw(Screen);
    Menu.fnOnTransition(NULL);
    FolderFixture = true;
    Menu.fnDraw(Screen);
    const int FolderStarts = Starts, FolderOpens = Opens;
    Menu.fnOnButton(kButton_B, kButtonState_Pressed, NULL);
    assert(Depth == 0 && Opens == FolderOpens);
    Menu.fnOnButton(kButton_Down, kButtonState_Pressed, NULL);
    Menu.fnDraw(Screen);
    Snapshot("backups-folders");
    assert(Text(Screen, "[Japan.v1]"));
    Menu.fnOnButton(kButton_A, kButtonState_Pressed, NULL); Menu.fnDraw(Screen);
    assert(Depth == 1 && Starts == FolderStarts && Text(Screen, "[Empty.folder]"));
    Snapshot("backups-inside-folder");
    Menu.fnOnButton(kButton_A, kButtonState_Pressed, NULL); Menu.fnDraw(Screen);
    assert(Depth == 2 && Text(Screen, "Empty folder"));
    Menu.fnOnButton(kButton_A, kButtonState_Pressed, NULL); Menu.fnDraw(Screen);
    assert(Depth == 2);
    Menu.fnOnButton(kButton_B, kButtonState_Pressed, NULL); Menu.fnDraw(Screen);
    assert(Depth == 1 && Text(Screen, "1/2"));
    Menu.fnOnButton(kButton_Down, kButtonState_Pressed, NULL);
    Menu.fnOnButton(kButton_A, kButtonState_Pressed, NULL); Menu.fnDraw(Screen);
    assert(Starts == FolderStarts + 1 && !strcmp(StartedName, "Pokemon"));
    Menu.fnOnButton(kButton_B, kButtonState_Pressed, NULL);
    assert(Depth == 1);
    assert(RomBrowserUI_SetComplete()); Menu.fnDraw(Screen);
    assert(Text(Screen, "2/2"));
    PCMode = kPCBackupModeState_On;
    Menu.fnOnButton(kButton_B, kButtonState_Pressed, NULL);
    Menu.fnOnButton(kButton_A, kButtonState_Pressed, NULL);
    assert(Depth == 1 && Starts == FolderStarts + 1);
    PCMode = kPCBackupModeState_Off;
    Menu.fnOnButton(kButton_B, kButtonState_Pressed, NULL); Menu.fnDraw(Screen);
    assert(Depth == 0 && Text(Screen, "2/2"));
    OpenResult = ESP_ERR_NOT_FOUND;
    Menu.fnOnButton(kButton_A, kButtonState_Pressed, NULL); Menu.fnDraw(Screen);
    assert(Depth == 1 && Text(Screen, "No SD card installed"));
    OpenResult = ESP_OK;
    Menu.fnOnButton(kButton_B, kButtonState_Pressed, NULL); Menu.fnDraw(Screen);
    assert(Depth == 0 && Text(Screen, "2/2"));
    assert(Starts == FolderStarts + 1 && !Text(Screen, "B: BACK"));
    Menu.fnOnTransition(NULL);
    lv_obj_t *Background = lv_img_create(Screen);
    lv_img_set_src(Background, &menu_system);
    lv_obj_set_pos(Background, 16, 7);
    CartBackupUI_RegisterStartCallback(BackupStart);
    CartBackupUI_Draw(Screen);
    assert(Text(Screen, "Back up\nto SD card"));
    lv_obj_t *Button = lv_obj_get_child(Screen, lv_obj_get_child_cnt(Screen) - 2);
    assert(lv_obj_get_style_radius(Button, 0) == LV_RADIUS_CIRCLE);
    assert(lv_obj_get_child_cnt(Button) == 2);
    Snapshot("cart-backup-button");
    PCMode = kPCBackupModeState_On;
    CartBackupUI_Draw(Screen);
    assert(Text(Screen, "Disable\nC. Magician\nin system\nsettings"));
    CartBackupUI_OnButton(kButton_A, kButtonState_Pressed, NULL);
    CartBackupUI_Draw(Screen);
    assert(BackupStarts == 0);
    assert(Text(Screen, "Disable\nC. Magician\nin system\nsettings"));
    Snapshot("cart-backup-disable-magician");
    PCMode = kPCBackupModeState_Off;
    CartBackupUI_Draw(Screen);
    assert(Text(Screen, "Back up\nto SD card"));
    CartBackupUI_OnButton(kButton_A, kButtonState_Pressed, NULL);
    assert(BackupStarts == 1);
    // Done: A goes back to the start, only the next one backs up again.
    CartBackupUI_SetComplete("/sdcard/CHROMAGIC/BACKUPS/Game Boy (Color)/TETRIS.gb");
    CartBackupUI_Draw(Screen);
    assert(Text(Screen, "Done\nTETRIS.gb"));
    CartBackupUI_OnButton(kButton_A, kButtonState_Pressed, NULL);
    CartBackupUI_Draw(Screen);
    assert(BackupStarts == 1 && Text(Screen, "Back up\nto SD card"));
    CartBackupUI_OnButton(kButton_A, kButtonState_Pressed, NULL);
    assert(BackupStarts == 2);
    // After a failure it tries again at once, as the screen says.
    CartBackupUI_SetError("TEST");
    CartBackupUI_OnButton(kButton_A, kButtonState_Pressed, NULL);
    assert(BackupStarts == 3);
    CartBackupUI_OnTransition(NULL);
    lv_obj_del(Background);
    puts("PASS: menu routing, list scrolling, exact file selection, progress, immediate completion, errors, cleanup, firmware layout");
    return 0;
}
