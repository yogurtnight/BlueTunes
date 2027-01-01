// SD GAMES as a whole: the menu's screen, the browser, the game library and
// the database on a made-up card (memfs), with background work in steps.
#include "memfs.h"
#include <assert.h>
#include "button.h"
#include "game_table.h"
#include "games.h"
#include "lvgl.h"
#include "nvs.h"
#include "osd.h"
#include "osd_shared.h"
#include "pc_backup_mode.h"
#include "rom_browser.h"
#include "rom_browser_ui.h"
#include "sd_card.h"
#include "tab_shared.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define ROOT "/sdcard/CHROMAGIC/BACKUPS"
#define CONSOLE ROOT "/Game Boy (Color)"
#define INDEX "/sdcard/CHROMAGIC/.games1.bin"

// --- The rest of the firmware -----------------------------------------------
static bool CardIn = true, GameRuns, PcOn, HoldTasks;
static int Mounts, LockDepth;
static size_t FreeRam = 100000;
static TickType_t Ticks;
static uint16_t Held;
static char Started[400];
static int Exits;
static uint8_t SavedView = 0xFF, SavedMoved = 0xFF;
static void (*Task)(void *);
static void (*OnDelay)(void);
esp_err_t SDCard_Mount(sdmmc_card_t **pp) { static int c; if (!CardIn) return ESP_ERR_NOT_FOUND; ++Mounts; *pp = (sdmmc_card_t *)&c; return ESP_OK; }
esp_err_t SDCard_Unmount(sdmmc_card_t *p) { (void)p; --Mounts; assert(Mounts >= 0); return ESP_OK; }
size_t heap_caps_get_free_size(unsigned Caps) { (void)Caps; return FreeRam; }
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *p) { return p; }
int xSemaphoreTake(SemaphoreHandle_t s, TickType_t t) { (void)s; (void)t; assert(LockDepth == 0); ++LockDepth; return 1; }
int xSemaphoreGive(SemaphoreHandle_t s) { (void)s; assert(LockDepth == 1); --LockDepth; return 1; }
static bool InTask;
static void RunTask(void) { if (Task == NULL) return; void (*p)(void *) = Task; Task = NULL; InTask = true; p(NULL); InTask = false; }
int xTaskCreate(void (*p)(void *), const char *n, unsigned s, void *a, unsigned pr, TaskHandle_t *h) { (void)n; (void)s; (void)a; (void)pr; (void)h; assert(Task == NULL); Task = p; return pdPASS; }
void vTaskDelete(TaskHandle_t t) { (void)t; }
void vTaskDelay(TickType_t t) { Ticks += t; assert(LockDepth == 0); if (OnDelay != NULL) { InTask = false; OnDelay(); InTask = true; } }
TickType_t xTaskGetTickCount(void) { return Ticks; }
uint16_t Button_GetHeld(void) { return Held; }
bool OSD_IsVisible(void) { return true; }
PCBackupModeState_t PCBackupMode_GetState(void) { return PcOn ? kPCBackupModeState_On : kPCBackupModeState_Off; }
esp_err_t FPGA_Tx_PulseButtons(uint16_t b) { (void)b; return ESP_OK; }
static bool SdGame = true;          // (the game that runs is from the SD card)
bool VirtualCart_IsBusy(void) { return false; }
bool VirtualCart_IsActive(void) { return !GameRuns || SdGame; }      // (HOME is one as well)
esp_err_t VirtualCart_Start(const char *p) { snprintf(Started, sizeof(Started), "%s", p); return ESP_OK; }
bool Home_CanExitGame(void) { return GameRuns; }
esp_err_t Home_ExitGame(void) { ++Exits; return ESP_OK; }
void Home_BeforeGameStart(void) {}
esp_err_t nvs_open(const char *a, int b, nvs_handle_t *c) { (void)b; assert(strcmp(a, "games") == 0); *c = 1; return ESP_OK; }
void nvs_close(nvs_handle_t h) { (void)h; }
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }
static uint8_t *Saved(const char *k) { return strcmp(k, "view") == 0 ? &SavedView : (assert(strcmp(k, "moved") == 0), &SavedMoved); }
static uint32_t SavedNames[2];
static bool AskNames;       // (the question about names: only in the tests of it)
esp_err_t nvs_get_u32(nvs_handle_t h, const char *k, uint32_t *p) { (void)h; *p = AskNames ? SavedNames[strcmp(k, "nameasked") == 0] : 9999; return ESP_OK; }
esp_err_t nvs_set_u32(nvs_handle_t h, const char *k, uint32_t v) { (void)h; SavedNames[strcmp(k, "nameasked") == 0] = v; return ESP_OK; }
esp_err_t nvs_get_u8(nvs_handle_t h, const char *k, uint8_t *p) { (void)h; if (*Saved(k) != 0xFF) *p = *Saved(k); return ESP_OK; }
esp_err_t nvs_set_u8(nvs_handle_t h, const char *k, uint8_t v) { (void)h; *Saved(k) = v; return ESP_OK; }
static uint32_t Table[256];
uint32_t esp_rom_crc32_le(uint32_t c, const uint8_t *p, size_t n) { c = ~c; while (n--) c = Table[(c ^ *p++) & 0xFF] ^ c >> 8; return ~c; }

// --- Games ------------------------------------------------------------------
// A ROM whose CRC32 is Crc (0: whatever it is): its last four bytes are chosen for that.
static void Rom(const char *pPath, const char *pTitle, uint8_t Flag, uint32_t Crc, size_t Size)
{
    uint8_t *b = malloc(Size);
    memset(b, 0xFF, Size);
    memcpy(b + 0x100, "\x00\xC3\x50\x01", 4);
    memset(b + 0x134, 0, 0x1C);
    memcpy(b + 0x134, pTitle, strlen(pTitle) > 15 ? 15 : strlen(pTitle));
    b[0x143] = Flag;
    static uint8_t Number;
    if (Crc == 0) b[0x14F] = ++Number;
    if (Crc != 0)
    {
        uint32_t c = ~Crc;
        for (int k = 3; k >= 0; --k)            // backwards through four unknown bytes
        {
            int i = 0;
            while (Table[i] >> 24 != c >> 24) ++i;
            c = (c ^ Table[i]) << 8 | (uint32_t)i;
        }
        c ^= ~esp_rom_crc32_le(0, b, Size - 4);
        memcpy(b + Size - 4, &c, 4);
        assert(esp_rom_crc32_le(0, b, Size) == Crc);
    }
    MemPut(pPath, b, Size, 0x50000000u + (uint32_t)Size);
    free(b);
}

// --- The screen -------------------------------------------------------------
static lv_obj_t *Screen;
static lv_color_t Frame[160 * 144], Buffer[160 * 144];
static void Flush(lv_disp_drv_t *d, const lv_area_t *a, lv_color_t *p)
{
    for (int y = a->y1; y <= a->y2; ++y) for (int x = a->x1; x <= a->x2; ++x) Frame[y * 160 + x] = *p++;
    lv_disp_flush_ready(d);
}
static void Draw(void)
{
    static Tab_DrawCtx_t Ctx;
    Ctx.pScreen = Screen;
    Ctx.AccentColor = lv_color_hex(0x66ff66);
    Ticks += 3;
    assert(RomBrowserUI_Draw(&Ctx) == kOSD_Result_Ok);
}
#undef FILE
#undef fflush
#undef fopen
#undef fwrite
#undef fclose
#undef fprintf
typedef struct _iobuf HostFile;
extern HostFile *fopen(const char *, const char *);
extern size_t fwrite(const void *, size_t, size_t, HostFile *);
extern int fclose(HostFile *), fprintf(HostFile *, const char *, ...);
static void Snapshot(const char *pName)
{
    lv_refr_now(NULL);
    const char *pDir = getenv("CHROMATIC_TEST_RENDER_DIR");
    if (pDir == NULL) return;
    char Path[512]; snprintf(Path, sizeof(Path), "%s/%s.ppm", pDir, pName);
    HostFile *f = fopen(Path, "wb"); assert(f);
    fprintf(f, "P6\n160 144\n255\n");
    for (size_t i = 0; i < 160 * 144; ++i)
    {
        const lv_color32_t c = {.full = lv_color_to32(Frame[i])};
        const unsigned char Rgb[3] = {c.ch.red, c.ch.green, c.ch.blue};
        fwrite(Rgb, 1, 3, f);
    }
    fclose(f);
}
#ifdef TRACE_LINES
#define TRACE (printf("line %d\n", __LINE__), fflush(0))
#else
#define TRACE (void)0
#endif
// Everything visible: "row|row|...|hint|position".
static char Seen[2000];
static void Collect(lv_obj_t *o)
{
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return;
    if (lv_obj_check_type(o, &lv_label_class) && lv_label_get_text(o)[0] != '\0') { strcat(Seen, lv_label_get_text(o)); strcat(Seen, "|"); }
}
static const char *See(void)
{
    // Rows from top to bottom, then the line below: by place.
    Seen[0] = '\0';
    lv_obj_update_layout(Screen);
    for (int y = 0; y < 144; ++y)
        for (uint32_t i = 0; i < lv_obj_get_child_cnt(Screen); ++i)
            if (lv_obj_get_y(lv_obj_get_child(Screen, i)) == y) Collect(lv_obj_get_child(Screen, i));
    return Seen;
}
#define SEE(Expected) do { TRACE; Draw(); const char *g = See(); if (strcmp(g, Expected) != 0) { \
    printf("FAILED line %d\n  got  %s\n  want %s\n", __LINE__, g, Expected); exit(1); } } while (0)
#define HAS(Expected) do { TRACE; Draw(); const char *g = See(); if (strstr(g, Expected) == NULL) { \
    printf("FAILED line %d\n  got  %s\n  want %s\n", __LINE__, g, Expected); exit(1); } } while (0)
static void Press(Button_t b) { Draw(); (void)RomBrowserUI_OnButton(b, kButtonState_Pressed, NULL); Draw(); }
static void Click(Button_t b) { Draw(); Held = 1u << b; Draw(); Held = 0; Draw(); }
static void Settle(void) { for (int k = 0; k < 10; ++k) { RunTask(); Draw(); } Ticks += 4000; Draw(); while (Ticks / 3000 % 2 != 0) ++Ticks; Draw(); }
static void Wait(void) { Ticks += 4000; Draw(); while (Ticks / 3000 % 2 != 0) ++Ticks; Draw(); }
static void Leave(void) { (void)RomBrowserUI_OnTransition(NULL); RunTask(); assert(Mounts == 0 && MemOpenFiles() == 0 && LockDepth == 0); }
static void Pick(int Row) { while (true) { Draw(); See(); break; } for (int k = 0; k < Row; ++k) Press(kButton_Down); Press(kButton_A); }
// From the top of any list to a view in the choice.
static void Choose(const char *pView)
{
    static const char *const kNames[] = {"All games", "Game Boy", "Game Boy Color", "Dual mode", "Color only", "Makers", "Genres", "Years", "Players", "Move games", "Rename games"};
    int Want = 0, Now = SavedView == 0xFF ? 0 : SavedView;
    while (strcmp(kNames[Want], pView) != 0) ++Want;
    if (Want == 10) Want = 9;           // (nothing to move)
    HAS("Show: ");
    Press(kButton_Up);                  // from the first game to "Show"
    Press(kButton_A);
    for (; Now < Want; ++Now) Press(kButton_Down);
    for (; Now > Want; --Now) Press(kButton_Up);
    Press(kButton_A);
}
// A new start of the Chromatic: what was in RAM is gone.
static void Restart(void) { Leave(); Games_Invalidate(); }

static void Library(const char *pWhere)
{
    char p[400];
#define AT(Name) (snprintf(p, sizeof(p), "%s/%s", pWhere, Name), p)
    Rom(AT("Tetris.gb"), "TETRIS", 0x00, 0x46DF91AD, 0x8000);                  // World, Rev 1
    Rom(AT("Pokemon Yellow.gbc"), "POKEMON YELLOW", 0x80, 0x7D527D62, 0x8000); // USA, Europe
    Rom(AT("Pokemon Crystal.gbc"), "PM_CRYSTAL", 0xC0, 0xEE6F5188, 0x8000);    // USA
    Rom(AT("Pokemon Silver.gbc"), "POKEMON_SLV", 0x80, 0x8AD48636, 0x8000);    // USA, Europe
    Rom(AT("Cat in a Plane.gbc"), "CATINAPLANE", 0xC0, 0, 0x8000);
    Rom(AT("Mine/dragonhym-v1.gbc"), "DHYM", 0xC0, 0, 0x8000);
    MemPut(AT("Mine/dragonhym-v1.sav"), "s", 1, 1);
    MemPut(AT("Pokemon Silver.sav"), "save", 4, 1);
    MemPut(AT("Pokemon Silver.rtc"), "rtc", 3, 1);
    MemPut(AT("Notes.txt"), "x", 1, 1);
    MemPut(AT("Broken.gb"), "not a game", 10, 1);
}

static void TestMoveAndLists(void)
{
    MemReset();
    SavedView = SavedMoved = 0xFF;
    Library(ROOT);
    MemPut("/sdcard/CHROMAGIC/GBMODE.TXT", "Pokemon Silver.gbc\nMine/dragonhym-v1.gbc\n", 41, 1);
    // The first time: moving is offered. Then the folders as before.
    SEE("Move your games and\nsaves into the folder\nGame Boy (Color)?|A: Yes  B: No|");
    Snapshot("games-move");
    Press(kButton_A);
    HAS("Moving games");
    RunTask();
    HAS("Show: All games|[Mine]|Broken|Cat In A Plane|Pokémon Crystal... (1.0)|Games moved|");
    Settle();
    assert(!MemExists(ROOT "/Tetris.gb") && MemExists(CONSOLE "/Tetris.gb") && MemExists(CONSOLE "/Pokemon Silver.sav") &&
           MemExists(CONSOLE "/Pokemon Silver.rtc") && MemExists(CONSOLE "/Mine/dragonhym-v1.sav") && !MemExists(ROOT ".MOV"));
    SEE("Show: All games|[Mine]|Broken|Cat In A Plane|Pokémon Crystal... (1.0)|2/8|");
    Snapshot("games-all");
    // Still in GB mode, in the folder too; its warning is gone.
    Press(kButton_A);
    HAS("(GB) Dragonyhm|SELECT: GB mode|1/1|");
    Click(kButton_Select); HAS("GB mode: Off");
    Click(kButton_Select); HAS("GB mode: On");
    Press(kButton_A);
    assert(strcmp(Started, CONSOLE "/Mine/dragonhym-v1.gbc") == 0);
    assert(RomBrowserUI_SetComplete());
    Press(kButton_B);
    HAS("[Mine]");
    SavedMoved = 1;

    // By kind.
    Choose("Game Boy"); Settle();
    SEE("Show: Game Boy|Cat In A Plane|Pokémon Yellow Version...|Tetris (1.1)|SELECT: GB mode|2/4|");
    Snapshot("games-gb");
    Choose("Game Boy Color"); Settle();
    SEE("Show: Game Boy Color|(GB) Dragonyhm|Pokémon Crystal... (1.0)|(GB) Pokémon Silver...|SELECT: GB mode|2/4|");
    Choose("Dual mode"); Settle();
    SEE("Show: Dual mode|Cat In A Plane|(GB) Dragonyhm|(GB) Pokémon Silver...|Pokémon Yellow Version...|SELECT: GB mode|2/5|");
    Choose("Color only"); Settle();
    SEE("Show: Color only|Pokémon Crystal Version (1.0)|SELECT: GB mode|2/2|");
    Click(kButton_Select); HAS("Color only: Force?");
    Settle();
    // Groups.
    Choose("Makers"); Settle();
    SEE("Show: Makers|ModRetro (1)|Nintendo (4)|Yogurt Night Production...|Unknown (1)|2/5|");
    Snapshot("games-makers");
    Press(kButton_Down); Press(kButton_A);
    SEE("Pokémon Crystal Version (1.0)|(GB) Pokémon Silver...|Pokémon Yellow Version...|Tetris (1.1)|SELECT: GB mode|1/4|");
    Press(kButton_Down); Press(kButton_A);
    assert(strcmp(Started, CONSOLE "/Pokemon Silver.gbc") == 0);
    assert(RomBrowserUI_SetComplete());
    HAS("2/4");                                                     // still in the group
    Press(kButton_B);
    HAS("3/5"); HAS("Show: Makers");
    Press(kButton_Up);
    Choose("Genres"); Settle();
    HAS("Role-playing (4)"); HAS("Action (1)");
    Snapshot("games-genres");
    Choose("Years"); Settle();
    HAS("Show: Years|1989 (1)|");
    Press(kButton_Up); Press(kButton_Up); HAS("2024 (1)|2025 (1)|Unknown (1)|8/8|"); Press(kButton_Down); Press(kButton_Down);
    Choose("Players"); Settle();
    HAS("1 player (");
    // Remembered.
    Restart(); Settle();
    HAS("Show: Players|1 player (");
    // LEFT and RIGHT are the tab's in the choice and the folders only.
    assert(RomBrowserUI_ClaimedButtons() != 0);
    Press(kButton_B);
    assert(RomBrowserUI_ClaimedButtons() == 0);
    Snapshot("games-choice");
    Press(kButton_B);
    HAS("Show: Players");
    Choose("All games"); Settle();
    assert(RomBrowserUI_ClaimedButtons() == 0);
}

static void TestDetails(void)
{
    // (goes on with the card of before)
    HAS("Show: All games|[Mine]|Broken|Cat In A Plane|");
    Press(kButton_Down); Press(kButton_Down);
    Click(kButton_Start);
    SEE("Cat In A Plane|Sam Lichtenstein / Yogurt Night Productions, LLC|2025  Action  1 player|Dual mode|Listed as: Game Boy|A: Change  B: Back|");
    Snapshot("games-info-cat");
    Press(kButton_A);
    HAS("Listed as: Game Boy Color|");
    size_t n;
    const char *p = (const char *)MemGet("/sdcard/CHROMAGIC/GAMETYPE.TXT", &n);
    assert(p != NULL && n > 12 && strncmp(p + 8, " GBC Cat in a Plane.gbc\n", 24) == 0);
    Press(kButton_B);
    HAS("4/8");
    Press(kButton_Down); Click(kButton_Start);
    HAS("Pokémon Crystal Version|Game Freak / Nintendo|");
    HAS("English (USA)  1.0  Color only|Listed as: Game Boy Color|A: Change");
    Snapshot("games-info-crystal");
    Click(kButton_Start);                           // START closes it, too
    HAS("5/8");
    // A game nobody knows, and one that isn't one.
    Press(kButton_Up); Press(kButton_Up); Click(kButton_Start);
    SEE("Broken|Not in the database|B: Back|");
    Press(kButton_A); Press(kButton_B);
    // The switch stays, also after a restart and when everything is listed anew.
    Restart(); Settle();
    Choose("Game Boy"); Settle();
    SEE("Show: Game Boy|Pokémon Yellow Version: Special Pikachu Edition|Tetris (1.1)|SELECT: GB mode|2/3|");
    Restart();
    assert(MemUnlink(INDEX) == 0);
    Settle();
    SEE("Show: Game Boy|Pokémon Yellow Version: Special Pikachu Edition|Tetris (1.1)|SELECT: GB mode|2/3|");
    // The original ones can't be switched.
    Press(kButton_Down); Click(kButton_Start);
    HAS("Tetris|"); HAS("Listed as: Game Boy|B: Back|");
    Press(kButton_A); HAS("Listed as: Game Boy|B: Back|");
    Press(kButton_B);
    // Changed on the computer: only new games are read as a whole.
    Leave();
    Rom(ROOT "/Mario.gb", "MARIO", 0, 0, 0x8000);
    MemReads = 0;
    Games_Invalidate();
    Settle();
    SEE("Show: Game Boy|Mario|Pokémon Yellow Version...|Tetris (1.1)|SELECT: GB mode|2/4|");
    assert(MemReads < 0x8000 + 20000);
    // Nothing changed: hardly anything is read.
    Leave(); MemReads = 0; Games_Invalidate(); Settle();
    assert(MemReads < 8000);
}

static void TestLater(void)
{
    // (goes on) One loose game: "Move games" in the choice, one by one. Taken names stay.
    Rom(ROOT "/Tetris.gb", "TETRIS", 0, 0, 0x8000);
    MemPut(ROOT "/Tetris.sav", "other", 5, 1);
    MemPut(ROOT "/Mario.sav", "m", 1, 1);
    MemPut(ROOT "/Mario.sav.old", "o", 1, 1);
    Leave(); Games_Invalidate(); Settle();
    GameRuns = true; Draw();
    Choose("Move games");                           // (its save is where it was started from)
    HAS("Exit your game first");
    GameRuns = false; Draw();
    Press(kButton_A); HAS("Move your games");
    Press(kButton_A); Settle();
    assert(MemExists(CONSOLE "/Mario.gb") && MemExists(CONSOLE "/Mario.sav") && MemExists(CONSOLE "/Mario.sav.old") && !MemExists(ROOT "/Mario.gb"));
    size_t n;
    assert(MemExists(ROOT "/Tetris.gb") && memcmp(MemGet(ROOT "/Tetris.sav", &n), "other", 5) == 0 && !MemExists(CONSOLE "/Tetris.sav"));
    HAS("Show: Game Boy|Mario|Pokémon Yellow Version...|Tetris (1.1, World)|Tetris (1.1, World)|");
    // While a game runs: "Exit Game" on top, and the cursor stays.
    HAS("2/5");
    GameRuns = true; HAS("Exit Game|Show: Game Boy|Mario|"); HAS("3/6");
    Snapshot("games-exit");
    Press(kButton_Up); Press(kButton_Up); Press(kButton_A);
    assert(Exits == 1); assert(RomBrowserUI_SetComplete());
    GameRuns = false; Settle(); HAS("Show: Game Boy|Mario|");
    // Without a card, and with an empty one.
    Leave(); Games_Invalidate(); CardIn = false; Settle();
    SEE("No SD card installed|A: Refresh|");
    CardIn = true; Press(kButton_A); Settle(); HAS("Show: Game Boy|Mario|");
    Leave(); Games_Invalidate(); MemReset(); Settle();
    SEE("No backups\non SD card|A: Refresh|");
    Press(kButton_A); Settle(); SEE("No backups\non SD card|A: Refresh|");
    Leave();
    SavedView = kGamesView_ColorOnly;               // (loaded once; so choose it)
    Rom(ROOT "/A.gb", "A", 0, 0, 0x8000);
    SavedView = kGamesView_GameBoy;
    Games_Invalidate(); Settle();
    Choose("Color only"); Settle();
    SEE("Show: Color only|No games here|1/1|");
    Snapshot("games-none");
    Press(kButton_B); Press(kButton_B); HAS("No games here");
    Leave();
}

// The power fails at any write while everything moves: nothing is ever lost,
// and the next time it is finished.
static void TestPower(void)
{
    for (int Loose = 0; Loose < 2; ++Loose)
    for (long Writes = 0; Writes < 60; ++Writes)
    {
        MemReset();
        SavedMoved = 1;
        Library(ROOT);
        if (Loose) Rom(CONSOLE "/There already.gb", "THERE", 0, 0, 0x8000);
        Games_Invalidate(); Settle();
        MemWritesLeft = Writes;
        Games_Move(); RunTask();
        MemWritesLeft = -1;
        Leave(); Games_Invalidate(); Settle();
        Games_Move(); Settle();
        static const char *const kFiles[] = {"Tetris.gb", "Pokemon Yellow.gbc", "Pokemon Silver.gbc", "Pokemon Silver.sav",
                                             "Pokemon Silver.rtc", "Mine/dragonhym-v1.gbc", "Mine/dragonhym-v1.sav", "Broken.gb"};
        for (size_t k = 0; k < sizeof(kFiles) / sizeof(kFiles[0]); ++k)
        {
            char p[400];
            snprintf(p, sizeof(p), "%s/%s", CONSOLE, kFiles[k]);
            if (!MemExists(p)) { printf("FAILED: %s is gone (loose %d, %ld writes)\n", p, Loose, Writes); exit(1); }
        }
        assert(!MemExists(ROOT ".MOV"));
        Leave();
    }
    // A card with no room left: the folders still work, and so do lists afterwards.
    MemReset(); SavedMoved = 1; Library(CONSOLE);
    Games_Invalidate(); Settle();
    Choose("Makers"); Settle(); Leave();
    (void)MemUnlink(INDEX);
    Games_Invalidate();
    MemWritesLeft = 0; Draw(); RunTask();
    HAS("Couldn't list games");
    SavedView = kGamesView_All;                     // (it shows that one now)
    HAS("Show: All games|[Mine]|");
    MemWritesLeft = -1;
    Leave();
}

// Files of exact copies get the game's title, with everything that belongs to them.
static void RenameLibrary(void)
{
    MemReset();
    Rom(CONSOLE "/POKEMON_SLV.gbc", "POKEMON_SLV", 0x80, 0x8AD48636, 0x8000);
    MemPut(CONSOLE "/POKEMON_SLV.sav", "silver", 6, 1);
    MemPut(CONSOLE "/POKEMON_SLV.rtc", "clock", 5, 1);
    Rom(CONSOLE "/Sub/pm crystal [!].gbc", "PM_CRYSTAL", 0xC0, 0xEE6F5188, 0x8000);
    MemPut(CONSOLE "/Sub/pm crystal [!].sav", "crystal", 7, 1);
    Rom(CONSOLE "/TETRIS.gb", "TETRIS", 0, 0x46DF91AD, 0x8000);                 // came out in several versions
    Rom(CONSOLE "/Yellow A (USA).gbc", "POKEMON YELLOW", 0x80, 0x7D527D62, 0x8000);     // twice
    Rom(CONSOLE "/Yellow B.gbc", "POKEMON YELLOW", 0x80, 0x7D527D62, 0x8000);
    MemPut(CONSOLE "/Yellow A (USA).sav", "a", 1, 1);
    MemPut(CONSOLE "/Yellow B.sav", "b", 1, 1);
    Rom(CONSOLE "/Pokemon Crystal (Hack).gbc", "PM_CRYSTAL", 0xC0, 0, 0x8000);  // not an exact copy: stays
    MemPut("/sdcard/CHROMAGIC/GBMODE.TXT", "POKEMON_SLV.gbc\n", 16, 1);
}
#define YELLOW CONSOLE "/Pokemon Yellow Version - Special Pikachu Edition"
static bool Holds(const char *pPath, const char *pText)
{
    size_t n;
    const void *const p = MemExists(pPath) ? MemGet(pPath, &n) : NULL;
    return p != NULL && n == strlen(pText) && memcmp(p, pText, n) == 0;
}
static void CheckRenamed(void)
{
    assert(MemExists(CONSOLE "/Pokemon Silver Version.gbc") && !MemExists(CONSOLE "/POKEMON_SLV.gbc"));
    assert(Holds(CONSOLE "/Pokemon Silver Version.sav", "silver") && Holds(CONSOLE "/Pokemon Silver Version.rtc", "clock"));
    assert(MemExists(CONSOLE "/Sub/Pokemon Crystal Version (1.0, USA).gbc") && Holds(CONSOLE "/Sub/Pokemon Crystal Version (1.0, USA).sav", "crystal"));
    assert(MemExists(CONSOLE "/Tetris (1.1).gb") && !MemExists(CONSOLE "/TETRIS.gb") && MemExists(CONSOLE "/Pokemon Crystal (Hack).gbc"));
    assert(MemExists(YELLOW " (USA, Europe).gbc") && Holds(YELLOW " (USA, Europe).sav", "a"));
    assert(MemExists(CONSOLE "/Yellow B.gbc") && Holds(CONSOLE "/Yellow B.sav", "b"));      // the same once more
    assert(!MemExists("/sdcard/CHROMAGIC/.rename") && MemExists("/sdcard/CHROMAGIC/GBMODE.TXT"));
    assert(GbMode_IsOn("/sdcard/CHROMAGIC/GBMODE.TXT", "Pokemon Silver Version.gbc"));
}
// Where a cartridge's backup goes.
static void TestBackupFolder(void)
{
    MemReset();
    MemPut(ROOT "/x.txt", "x", 1, 1);
    assert(!MemExists(CONSOLE "/POKEMON_SLVAAXE.gbc"));
    assert(strcmp(Games_BackupFolder("POKEMON_SLVAAXE", "gbc"), CONSOLE) == 0);      // makes the folder
    struct stat Now;
    assert(stat(CONSOLE, &Now) == 0 && S_ISDIR(Now.st_mode));
    Rom(CONSOLE "/POKEMON_SLVAAXE.gbc", "POKEMON_SLVAAXE", 0x80, 0x8AD48636, 0x8000);
    assert(strcmp(Games_BackupFolder("POKEMON_SLVAAXE", "gbc"), CONSOLE) == 0);      // again: replaces that one
    Rom(ROOT "/TETRIS.gb", "TETRIS", 0, 0x46DF91AD, 0x8000);
    assert(strcmp(Games_BackupFolder("TETRIS", "gb"), ROOT) == 0);                   // still loose: replaced there
    assert(strcmp(Games_BackupFolder("TETRIS", "gbc"), CONSOLE) == 0);
    MemPut(ROOT "/HALF.gb.old", "x", 1, 1);
    assert(strcmp(Games_BackupFolder("HALF", "gb"), ROOT) == 0);                     // the power failed while replacing it
    Games_Invalidate(); Settle(); Choose("All games"); Settle(); Leave();
    HAS("Pokémon Silver Version|");
    // A repro whose ROM isn't quite the original's: its title, and that it's another one.
    Leave(); MemReset();
    Rom(CONSOLE "/POKEMON YELLOW (modified).gbc", "POKEMON YELLOW", 0x80, 7, 0x8000);
    Rom(CONSOLE "/POKEMON_SLVAAXE (modified).gbc", "POKEMON_SLVAAXE", 0x80, 8, 0x8000);
    Games_Invalidate(); Settle(); Leave(); Draw(); See();
    HAS("(modified)|"); HAS("Pokémon Silver Version (modified)|");
    Leave();
}

// Long texts scroll to their very end, although the hint below changes and the
// info is read again meanwhile.
static lv_obj_t *LabelWith(const char *pText)
{
    for (uint32_t k = 0; k < lv_obj_get_child_cnt(Screen); ++k)
    {
        lv_obj_t *const p = lv_obj_get_child(Screen, k);
        if (lv_obj_check_type(p, &lv_label_class) && !lv_obj_has_flag(p, LV_OBJ_FLAG_HIDDEN) && strstr(lv_label_get_text(p), pText) != NULL) return p;
    }
    return NULL;
}
static void ScrollsThrough(const char *pText)
{
    lv_obj_t *const pLabel = LabelWith(pText);
    assert(pLabel != NULL && lv_label_get_long_mode(pLabel) == LV_LABEL_LONG_SCROLL_CIRCULAR);
    const char *const pAll = lv_label_get_text(pLabel);
    const int Width = lv_txt_get_width(pAll, strlen(pAll), lv_obj_get_style_text_font(pLabel, 0), lv_obj_get_style_text_letter_space(pLabel, 0), LV_TEXT_FLAG_NONE);
    int Furthest = 0;
    assert(Width > 126);
    for (int Ms = 0; Ms < 40000; Ms += 20)
    {
        lv_tick_inc(20); Ticks += 20;
        lv_timer_handler(); Draw();
        if (-((lv_label_t *)pLabel)->offset.x > Furthest) Furthest = -((lv_label_t *)pLabel)->offset.x;
    }
    printf("scrolls %d of %d px: %s\n", Furthest, Width - 126, pText);
    assert(Furthest >= Width - 126);
}
static void TestScroll(void)
{
    MemReset();
    Rom(CONSOLE "/Yellow.gbc", "POKEMON YELLOW", 0x80, 0x7D527D62, 0x8000);
    Rom(CONSOLE "/Yellow Two.gbc", "POKEMON YELLOW", 0x80, 0x7D527D62, 0x100000);
    MemCalls = 0;
    Games_Invalidate(); Settle(); Leave(); Draw(); Choose("Game Boy"); Settle();
    printf("reads from the card for 1 MB: %u\n", MemCalls);
    assert(MemReads > 0x100000 && MemCalls < 2000);         // big ones: as single bytes it takes minutes
    ScrollsThrough("Special Pikachu Edition");
    Click(kButton_Start); Draw();
    ScrollsThrough("Special Pikachu Edition"); ScrollsThrough("1999"); ScrollsThrough("English (USA, Europe)");
    Press(kButton_B); Leave();
}

// Everything renamed, then a cartridge is backed up: asked about that one too.
static void TestDumpAfterRename(void)
{
    SavedMoved = 1; SavedNames[0] = SavedNames[1] = 0; AskNames = false;
    MemReset();
    Rom(CONSOLE "/pm crystal [!].gbc", "PM_CRYSTAL", 0xC0, 0xEE6F5188, 0x8000);
    Games_Invalidate(); Settle();
    Choose("All games"); Settle(); AskNames = true; SavedNames[0] = SavedNames[1] = 0; Leave();
    HAS("Name your files"); Press(kButton_A); HAS("Renaming games"); RunTask(); HAS("Games renamed"); Settle();
    Leave(); HAS("Show: All games|Pokémon Crystal");
    Rom(ROOT "/POKEMON_SLVAAXE.gbc", "POKEMON_SLVAAXE", 0x80, 0x8AD48636, 0x8000);
    MemPut(ROOT "/POKEMON_SLVAAXE.sav", "silver", 6, 1);
    Games_Invalidate(); Settle();
    Leave(); HAS("Name your files"); Press(kButton_A); RunTask(); HAS("Games renamed"); Settle();
    assert(MemExists(ROOT "/Pokemon Silver Version.gbc") && MemExists(ROOT "/Pokemon Silver Version.sav"));
    // A cartridge game may run meanwhile, a game from the SD card not.
    Rom(ROOT "/PM_CRYSTAL.gbc", "PM_CRYSTAL", 0xC0, 0x3358E30A, 0x10000);
    GameRuns = true;
    Games_Invalidate(); Leave(); HAS("Exit Game|Show: All games|"); Settle(); Leave(); HAS("Exit Game|Show: All games|");
    SdGame = false;
    Leave(); HAS("Name your files"); Press(kButton_A); RunTask(); HAS("Games renamed"); Settle();
    GameRuns = false; SdGame = true;
    // Not an exact copy, but it is named like the cartridge calls itself.
    Rom(ROOT "/POKEMON_GLDAAUE.gbc", "POKEMON_GLDAAUE", 0x80, 1, 0x8000);
    Rom(ROOT "/Some Hack.gbc", "POKEMON_GLDAAUE", 0x80, 2, 0x8000);
    Games_Invalidate(); Leave(); Draw(); Settle(); Leave(); Draw();
    HAS("Pokémon Gold Version|");
    Choose("Makers"); Settle(); HAS("Nintendo (4)|Unknown (1)|");
    Choose("All games"); Settle();
    Leave();
}
static void TestRename(void)
{
    SavedMoved = 1; SavedNames[0] = SavedNames[1] = 0; AskNames = true;
    RenameLibrary();
    Games_Invalidate(); Settle();
    Choose("All games"); Settle(); Leave();
    // Offered; "no" is remembered until there are more of them.
    SEE("Name your files like\nthe games? Saves are\nrenamed as well.|A: Yes  B: No|");
    Snapshot("games-rename");
    Press(kButton_B); HAS("Show: All games|[Sub]|");
    Leave(); HAS("Show: All games|[Sub]|"); Restart(); Settle(); Leave(); HAS("Show: All games|[Sub]|");
    Rom(CONSOLE "/new.gbc", "PM_CRYSTAL", 0xC0, 0xEE6F5188, 0x8000);
    Leave(); Games_Invalidate(); Settle(); Leave(); HAS("Name your files");
    assert(MemUnlink(CONSOLE "/new.gbc") == 0);
    Press(kButton_B); Leave(); Games_Invalidate(); Settle();
    // From the choice, too. Not while a game runs.
    GameRuns = true; Draw(); Choose("Rename games"); HAS("Exit your game first"); GameRuns = false; Draw();
    MemReads = 0;
    Press(kButton_A); HAS("Name your files"); Press(kButton_A);
    HAS("Renaming games"); RunTask(); HAS("Not all renamed"); Settle();
    CheckRenamed();
    HAS("Show: All games|[Sub]|");
    Snapshot("games-renamed");
    assert(MemReads < 40000);                       // nothing is read as a whole again (6 x 32 KB)
    Leave(); Settle(); HAS("Show: All games|[Sub]|"); Leave();
    // The power fails anywhere: afterwards it goes on, and nothing gets mixed up.
    for (long Writes = 0; Writes < 90; ++Writes)
    {
        RenameLibrary();
        Games_Invalidate(); Settle(); Leave(); Settle();
        MemWritesLeft = Writes;
        Games_Rename(); RunTask();
        if (Writes == 89) assert(MemWritesLeft > 0);        // (it got to the end)
        MemWritesLeft = -1;
        Leave(); Games_Invalidate(); Settle();
        // Every game has its save next to it, whatever its name is now.
        assert(Holds(CONSOLE "/POKEMON_SLV.sav", "silver") == MemExists(CONSOLE "/POKEMON_SLV.gbc"));
        assert(Holds(CONSOLE "/Pokemon Silver Version.sav", "silver") == MemExists(CONSOLE "/Pokemon Silver Version.gbc"));
        assert(Holds(CONSOLE "/Yellow B.sav", "b") == MemExists(CONSOLE "/Yellow B.gbc"));
        Games_Rename(); Settle(); Leave(); Settle();
        CheckRenamed();
        Leave();
    }
    AskNames = false;
}

static int Compare(const void *a, const void *b) { return strcasecmp(*(char *const *)a, *(char *const *)b); }
static int DelayCalls;
static void PlayWhileReading(void)      // the menu is used while games are read
{
    static const Button_t kButtons[] = {kButton_Down, kButton_Right, kButton_A, kButton_B, kButton_Left, kButton_Up, kButton_B, kButton_A};
    if (++DelayCalls % 3 != 0) return;
    Press(kButtons[rand() % 8]);
    if (rand() % 5 == 0) Click(kButton_Start);
    if (strstr(See(), "Loading") != NULL) (void)RomBrowserUI_SetComplete();
}
static void TestMany(void)
{
    enum { kGames = 1500 };
    static char *Names[kGames];
    MemReset(); SavedMoved = 1;
    for (int k = 0; k < kGames; ++k)
    {
        char p[300], n[100];
        snprintf(n, sizeof(n), "%c%s game with quite a long name, the same at first %d.gb", "abcdefgHIJKLMnopqrst1!"[rand() % 22], rand() % 2 ? "x" : "Y", k);
        Names[k] = strdup(n);
        snprintf(p, sizeof(p), "%s/%s/%s", CONSOLE, k % 3 == 0 ? "One" : k % 3 == 1 ? "Two/Three" : "Four", n);
        Rom(p, "X", 0, 0, 0x150);
    }
    qsort(Names, kGames, sizeof(char *), Compare);
    for (int Ram = 0; Ram < 2; ++Ram)
    {
        FreeRam = Ram == 0 ? 100000 : 12 * 1024 + 2100;
        (void)MemUnlink(INDEX);
        Games_Open(); Games_Invalidate(); Games_Close(); Games_Open(); RunTask();
        size_t Count;
        assert(Games_SetList(kGamesView_GameBoy, kGames_NoGroup, &Count) == ESP_OK && Count == kGames);
        size_t Letters = 0;
        for (size_t k = 0; k < Count; ++k)
        {
            char p[300];
            char Shown[200]; uint32_t Key;
            assert(Games_At(k, p, sizeof(p), Shown, sizeof(Shown), &Key) && Games_RowOf(Key, 0) == k);
            if (strcasecmp(strrchr(p, '/') + 1, Names[k]) != 0) { printf("FAILED %u: %s, not %s\n", (unsigned)k, p, Names[k]); exit(1); }
        }
#define LETTER(k) (tolower(Names[k][0]) < 'a' ? 0 : tolower(Names[k][0]))
        for (size_t k = 0; k < Count; k = Games_Jump(k, true), ++Letters)
        {
            assert(k == 0 || LETTER(k) != LETTER(k - 1));
            if (k > 0) assert(Games_Jump(k, false) < k && LETTER(Games_Jump(k, false)) == LETTER(k - 1));
            if (LETTER(k) == LETTER(Count - 1)) { assert(Games_Jump(k, true) == Count - 1); break; }
            if (LETTER(k + 1) == LETTER(k)) assert(Games_Jump(k + 1, false) == k);
        }
        assert(Letters == 20);
        Games_Close(); RunTask();
        assert(MemOpenFiles() == 0 && Mounts == 0);
    }
    FreeRam = 100000;
    // Buttons at random while the games are being read, again and again.
    srand(5);
    for (int Round = 0; Round < 12; ++Round)
    {
        (void)MemUnlink(INDEX);
        Games_Invalidate();
        for (int k = 0; k < 40; ++k) Rom(CONSOLE "/Four/big.gb", "BIG", 0x80, 0, 0x4000 * (size_t)(1 + Round));
        OnDelay = PlayWhileReading;
        for (int k = 0; k < 400; ++k) { DelayCalls = 2; PlayWhileReading(); RunTask(); }
        OnDelay = NULL;
        Leave();
    }
    for (int k = 0; k < kGames; ++k) free(Names[k]);
}

static void TestTable(void)
{
    GameInfo_t i;
    uint32_t Crc = 0x46DF91AD;
    GameTable_Find("TETRIS", "x.gb", &Crc, &i);
    assert(strcmp(GameTable_Title(i.Title), "Tetris") == 0 && strcmp(GameTable_Maker(i.Publisher), "Nintendo") == 0 && i.Year == 19);
    GameTable_Find("", "", NULL, &i);
    assert(i.Title == 0 && i.Notes == 0);
    GameTable_Find("SOMETHING", "Cat In A Plane (v1.1).gb", NULL, &i);
    assert(strcmp(GameTable_Title(i.Title), "Cat In A Plane") == 0 && i.Notes == 3 && i.Year == 55 && i.Month == 12 && i.Day == 13);
    GameTable_Find("CATONASNOWBOARD\x80", "a.gb", NULL, &i);
    assert(strcmp(GameTable_Title(i.Title), "Cat On A Snowboard") == 0);
    GameTable_Find("CATINA", "Catina.gb", NULL, &i);
    assert(i.Title == 0);
    // Not an exact copy: by its name, however that is written.
    static const char *const kNames[][2] = {
        {"Super Mario Bros. Deluxe (English).gbc", "Super Mario Bros. Deluxe"}, {"SUPER_MARIO_BROS_DELUXE.GBC", "Super Mario Bros. Deluxe"},
        {"Super Mario Land.gb", "Super Mario Land"}, {"Super Mario Land II.gb", "Super Mario Land 2: 6 Golden Coins"},
        {"Legend of Zelda, The - Link's Awakening DX (English).gbc", "The Legend of Zelda: Link's Awakening DX"},
        {"The Legend of Zelda Links Awakening DX [!].gbc", "The Legend of Zelda: Link's Awakening DX"},
        {"Pokemon Yellow Version (English)-patched.gb", "Pokémon Yellow Version: Special Pikachu Edition"},
        {"Pokémon Crystal.gbc", "Pokémon Crystal Version"}, {"Pokemon Crystal Legacy.gbc", ""}, {"a.gb", ""}, {".gb", ""}, {"(USA).gb", ""},
        {"ポケモン.gb", ""}, {"abcdefghijklmnopqrstuvwxyz the abcdefghi.gb", ""}, {"Dr. Mario.gb", "Dr. Mario"},
    };
    for (size_t k = 0; k < sizeof(kNames) / sizeof(kNames[0]); ++k)
    {
        GameTable_Find("", kNames[k][0], NULL, &i);
        if (strcmp(GameTable_Title(i.Title), kNames[k][1]) != 0) { printf("FAILED %s: %s\n", kNames[k][0], GameTable_Title(i.Title)); exit(1); }
        assert((i.Notes & kGameNote_Exact) == 0 && i.Release == 0);
    }
    // The three English Crystals, by their fingerprints.
    static const struct { uint32_t Crc; const char *pRelease; } kCrystals[] = {
        {0xBB6DD80C, "English (Australia)"},
        {0xEE6F5188, "English (USA)  1.0"},
        {0x3358E30A, "English (USA, Europe)  1.1"},
    };
    for (size_t k = 0; k < 3; ++k)
    {
        char Release[64];
        GameTable_Find("PM_CRYSTAL", "x.gbc", &kCrystals[k].Crc, &i);
        GameTable_Release(i.Release, Release, sizeof(Release));
        assert(strcmp(GameTable_Title(i.Title), "Pokémon Crystal Version") == 0 && strcmp(Release, kCrystals[k].pRelease) == 0);
        assert((i.Notes & kGameNote_Exact) != 0 && i.Year >= 30);
        static const char *const kAlone[] = {" (1.0)", " (1.1)", ""}, *const kTwin[] = {" (1.0, USA)", " (1.1, USA, Europe)", " (Australia)"};
        const size_t w = strstr(kCrystals[k].pRelease, "1.0") ? 0 : strstr(kCrystals[k].pRelease, "1.1") ? 1 : 2;
        char Name[128], Want[128];
        for (int Twin = 0; Twin < 2; ++Twin)
        {
            const char *const pEnd = Twin ? kTwin[w] : kAlone[w];
            GameTable_ShownName(i.Title, i.Release, false, Twin != 0, "x.gbc", Name, sizeof(Name));
            snprintf(Want, sizeof(Want), "Pokémon Crystal Version%s", pEnd);
            assert(strcmp(Name, Want) == 0);
            assert(GameTable_FileName(i.Title, i.Release, Twin != 0, "x.gbc", Name, sizeof(Name)));
            snprintf(Want, sizeof(Want), "Pokemon Crystal Version%s.gbc", pEnd);
            assert(strcmp(Name, Want) == 0);
        }
    }
    for (uint16_t k = 2; k <= GameTable_NumMakers(); ++k) assert(strcasecmp(GameTable_Maker(k - 1), GameTable_Maker(k)) <= 0);
    assert(GameTable_Maker(0)[0] == '\0' && GameTable_Maker(9999)[0] == '\0' && GameTable_Genre(99)[0] == '\0');
}

int main(void)
{
    for (uint32_t k = 0; k < 256; ++k) { uint32_t c = k; for (int b = 0; b < 8; ++b) c = c & 1 ? c >> 1 ^ 0xEDB88320u : c >> 1; Table[k] = c; }
    lv_init(); OSD_Common_Init();
    static lv_disp_draw_buf_t DrawBuffer; lv_disp_draw_buf_init(&DrawBuffer, Buffer, NULL, 160 * 144);
    static lv_disp_drv_t Driver; lv_disp_drv_init(&Driver);
    Driver.hor_res = 160; Driver.ver_res = 144; Driver.draw_buf = &DrawBuffer; Driver.flush_cb = Flush;
    lv_disp_drv_register(&Driver);
    Screen = lv_scr_act();
    lv_obj_set_style_bg_color(Screen, lv_color_hex(0x111111), 0);
    assert(RomBrowser_Init() == ESP_OK);
    TestTable();        puts("table ok");
    TestMoveAndLists(); puts("move and lists ok");
    TestDetails();      puts("details ok");
    TestLater();        puts("later ok");
    TestPower();        puts("power ok");
    TestBackupFolder(); printf("backup folder ok\n");
    TestScroll(); printf("scrolling ok\n");
    TestDumpAfterRename(); printf("backup after renaming ok\n");
    TestRename(); printf("rename ok\n");
    TestMany();
    puts("PASS: SD games: moving, kinds, groups, details, power failures, 1500 games");
}
