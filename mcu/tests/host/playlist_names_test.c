// Playlists named on a computer (any characters, long names) and renaming them
// on the Chromatic. The card is a list of file names in memory.
#include <assert.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char Files[8][300];
static size_t FileCount, Next;
static struct dirent Entry;
static int DirHandle, Renames;
static const char *RefuseTo;           // the card refuses this new name

static const char *Base(const char *p) { const char *s = strrchr(p, '/'); return s ? s + 1 : p; }
static DIR *FakeOpenDir(const char *p) { (void)p; Next = 0; return (DIR *)&DirHandle; }
static struct dirent *FakeReadDir(DIR *d)
{
    (void)d;
    if (Next >= FileCount) return NULL;
    snprintf(Entry.d_name, sizeof(Entry.d_name), "%s", Files[Next++]);
    return &Entry;
}
static int FakeCloseDir(DIR *d) { (void)d; return 0; }
static int FakeRename(const char *pFrom, const char *pTo)
{
    if (RefuseTo != NULL && strcmp(Base(pTo), RefuseTo) == 0) return -1;
    for (size_t k = 0; k < FileCount; ++k)
        if (strcmp(Files[k], Base(pFrom)) == 0)
        {
            snprintf(Files[k], sizeof(Files[k]), "%s", Base(pTo));
            ++Renames;
            return 0;
        }
    return -1;
}
// Every playlist file opens, and is empty.
static FILE *FakeOpen(const char *p, const char *m) { (void)p; (void)m; return (FILE *)&DirHandle; }
static int FakeClose(FILE *f) { (void)f; return 0; }
static char *FakeGets(char *p, int n, FILE *f) { (void)p; (void)n; (void)f; return NULL; }
#define opendir FakeOpenDir
#define readdir FakeReadDir
#define closedir FakeCloseDir
#define rename FakeRename
#define fopen FakeOpen
#define fclose FakeClose
#define fgets FakeGets
#include "../../main/playlists.c"
#undef opendir
#undef readdir
#undef closedir
#undef rename
#undef fopen
#undef fclose
#undef fgets

#include "audio_ui.h"
#include "lvgl.h"
#include "osd_shared.h"
#include "tab_shared.h"

static sdmmc_card_t Card;
esp_err_t SDCard_Mount(sdmmc_card_t **pp) { *pp = &Card; return ESP_OK; }
esp_err_t SDCard_Unmount(sdmmc_card_t *p) { (void)p; return ESP_OK; }
esp_err_t esp_console_cmd_register(const esp_console_cmd_t *p) { (void)p; return ESP_OK; }
static uint16_t Held;
uint16_t Button_GetHeld(void) { return Held; }

static AudioUIBtStatus_t Bt;
static AudioUIMusicStatus_t Music;
static void GetBt(AudioUIBtStatus_t *p) { *p = Bt; }
static void GetMusic(AudioUIMusicStatus_t *p) { *p = Music; }

static lv_color_t Frame[160 * 144], Buffer[160 * 144];
static void Flush(lv_disp_drv_t *pDrv, const lv_area_t *a, lv_color_t *c)
{
    for (int y = a->y1; y <= a->y2; ++y) for (int x = a->x1; x <= a->x2; ++x) Frame[y * 160 + x] = *c++;
    lv_disp_flush_ready(pDrv);
}
static lv_obj_t *Screen;
static Tab_DrawCtx_t Draw;
static bool Shows(lv_obj_t *pObj, const char *pText)
{
    lv_obj_update_layout(pObj);
    if (lv_obj_check_type(pObj, &lv_label_class) && !lv_obj_has_flag(pObj, LV_OBJ_FLAG_HIDDEN) &&
        strstr(lv_label_get_text(pObj), pText) != NULL) return true;
    for (uint32_t k = 0; k < lv_obj_get_child_cnt(pObj); ++k)
        if (Shows(lv_obj_get_child(pObj, k), pText)) return true;
    return false;
}
static void Press(Button_t b) { AudioUI_OnButton(b, kButtonState_Pressed, NULL); AudioUI_Draw(&Draw); }
static void Erase(void)                 // a click of START
{
    Held = 1u << kButton_Start; AudioUI_Draw(&Draw);
    Held = 0; AudioUI_Draw(&Draw); AudioUI_Draw(&Draw);
}
static void Shot(const char *pName)
{
    lv_refr_now(NULL);
    const char *Dir = getenv("CHROMATIC_TEST_RENDER_DIR");
    if (Dir == NULL) return;
    char Path[400];
    snprintf(Path, sizeof(Path), "%s/%s.ppm", Dir, pName);
    FILE *f = fopen(Path, "wb");
    assert(f);
    fprintf(f, "P6\n160 144\n255\n");
    for (int k = 0; k < 160 * 144; ++k)
    {
        const uint32_t c = lv_color_to32(Frame[k]);
        const unsigned char r[3] = {(c >> 16) & 255, (c >> 8) & 255, c & 255};
        fwrite(r, 1, 3, f);
    }
    fclose(f);
}

#define JP "\xE5\xA4\x9C\xE3\x81\xAE\xE6\x9B\xB2"                        // Japanese
#define RU "\xD0\x9C\xD1\x83\xD0\xB7\xD1\x8B\xD0\xBA\xD0\xB0"            // Russian
#define FR "\xC3\x89t\xC3\xA9"                                           // Ete, with accents

#define MIX "K-pop \xEB\x85\xB8\xEB\x9E\x98"                               // Korean

// From the list of playlists to this one's rename screen.
static void OpenRename(const char *pName)
{
    size_t Index = 0;
    while (strcmp(Playlists_NameAt(Index), pName) != 0) ++Index;
    while (!Shows(Screen, "A: Make a new playlist")) Press(kButton_Up);  // row 0
    for (size_t k = 0; k <= Index; ++k) Press(kButton_Down);
    Press(kButton_A);
    assert(Shows(Screen, "Play all"));
    Press(kButton_Down);
    Press(kButton_A);
}

// A Mac's file names have accents (and the parts of kana and Korean) as
// characters of their own.
#define MAC "Beyonce\xCC\x81"
static void TestMacNames(void)
{
    static const char *const kNames[][2] = {
        {MAC " Halo", "Beyonc\xC3\xA9 Halo"},
        {"\xE3\x81\x8B\xE3\x82\x99", "\xE3\x81\x8C"},                            // ga
        {"\xE1\x84\x89\xE1\x85\xA1\xE1\x84\x85\xE1\x85\xA1\xE1\x86\xBC", "\xEC\x82\xAC\xEB\x9E\x91"},     // sa-rang
        {"u\xCC\x88\xCC\x84", "\xC7\x96"},                                       // two accents
        {"x\xCC\x81y", "xy"}, {"\xCC\x81y", "y"},                                 // none the font has
        {"\xC3\xA9\xEC\x82\xAC\xE3\x81\x8C", "\xC3\xA9\xEC\x82\xAC\xE3\x81\x8C"},     // as they were
    };
    char Out[100];
    for (size_t k = 0; k < sizeof(kNames) / sizeof(kNames[0]); ++k)
    {
        OSD_NameText(kNames[k][0], Out, sizeof(Out), false);
        assert(strcmp(Out, kNames[k][1]) == 0);
    }
    assert(OSD_LetterBytes("e\xCC\x81x") == 3 && OSD_LetterBytes("xe") == 1 && OSD_LetterBytes("\xE1\x84\x85\xE1\x85\xA1\xE1\x86\xBC!") == 9);
}

int main(void)
{
    char Long[200] = "";
    for (int k = 0; k < 14; ++k) strcat(Long, JP);                       // 126 bytes: used to be left out
    snprintf(Files[0], 300, "%s", FR ".m3u8");
    snprintf(Files[1], 300, "%s", RU ".m3u8");
    snprintf(Files[2], 300, "%s", JP ".m3u");
    snprintf(Files[3], 300, "%s.m3u8", Long);
    FileCount = 4;

    size_t Count = 0;
    assert(Playlists_Refresh(&Count) == ESP_OK && Count == 4);
    assert(strcmp(Playlists_NameAt(0), FR) == 0 && strcmp(Playlists_NameAt(1), RU) == 0);
    assert(strcmp(Playlists_NameAt(2), JP) == 0 && strcmp(Playlists_NameAt(3), Long) == 0);

    // Whatever a computer put in the name can stay when it's changed.
    size_t Index = 9;
    assert(Playlists_Rename(2, JP " 2", &Index) == ESP_OK && Renames == 1);
    assert(strcmp(Playlists_NameAt(Index), JP " 2") == 0);
    snprintf(Files[2], 300, "%s", JP ".m3u");
    assert(Playlists_Refresh(&Count) == ESP_OK && Count == 4);
    assert(Playlists_Rename(2, "a\nb", &Index) == ESP_ERR_INVALID_ARG && Renames == 1);
    char Huge[300];
    memset(Huge, 'x', 299); Huge[299] = '\0';
    assert(Playlists_Rename(2, Huge, &Index) == ESP_ERR_INVALID_SIZE && Renames == 1);
    // The card says the name is taken (capitals of accented letters): it goes back.
    assert(strcmp(Files[2], JP ".m3u") == 0);
    RefuseTo = "taken.m3u";
    assert(Playlists_Rename(2, "taken", &Index) == ESP_FAIL && strcmp(Files[2], JP ".m3u") == 0);
    RefuseTo = NULL;
    Renames = 0;
    // A long computer name can be replaced.
    assert(Playlists_Rename(3, "Night", &Index) == ESP_OK && Renames == 1);
    assert(strcmp(Playlists_NameAt(Index), "Night") == 0);
    snprintf(Files[3], 300, "%s.m3u8", Long);
    Renames = 0;

    lv_init();
    OSD_Common_Init();
    TestMacNames();
    static lv_disp_draw_buf_t D;
    lv_disp_draw_buf_init(&D, Buffer, NULL, 160 * 144);
    static lv_disp_drv_t V;
    lv_disp_drv_init(&V);
    V.hor_res = 160; V.ver_res = 144; V.draw_buf = &D; V.flush_cb = Flush;
    lv_disp_drv_register(&V);
    Screen = lv_scr_act();
    lv_obj_set_style_bg_color(Screen, lv_color_hex(0), 0);
    const AudioUIBackend_t B = {
        .GetBtStatus = GetBt, .GetMusicStatus = GetMusic,
        .RefreshPlaylists = Playlists_Refresh, .PlaylistName = Playlists_NameAt,
        .PlaylistSongCount = Playlists_SongCountAt, .CreatePlaylist = Playlists_Create,
        .DeletePlaylist = Playlists_Delete, .RenamePlaylist = Playlists_Rename,
        .OpenPlaylist = Playlists_Open, .PlaylistSongAt = Playlists_SongAt,
        .ClosePlaylist = Playlists_Close, .ReleasePlaylists = Playlists_Release,
        .MaxPlaylistName = kPlaylists_MaxName,
    };
    AudioUI_RegisterBackend(&B);
    Draw = (Tab_DrawCtx_t){.pScreen = Screen, .AccentColor = lv_color_hex(0x33ccff)};
    AudioUI_Draw(&Draw);
    for (int k = 0; k < 3; ++k) Press(kButton_Up);                       // Music
    Press(kButton_A);
    for (int k = 0; k < 6; ++k) Press(kButton_Down);
    assert(Shows(Screen, "Playlists"));
    Press(kButton_A);
    assert(Shows(Screen, FR) && Shows(Screen, RU) && Shows(Screen, JP));
    Shot("p-names");

    // Rename, then A without touching anything: the file keeps its name.
    OpenRename(JP);
    assert(Shows(Screen, "New name:") && Shows(Screen, JP "[_]"));
    Shot("p-rename");
    Press(kButton_A);
    assert(!Shows(Screen, "New name:") && Renames == 0);
    // Type after it: the Japanese stays. Up/Down on it changes nothing.
    Press(kButton_A);
    Press(kButton_Left);
    assert(Shows(Screen, "[\xE6\x9B\xB2]"));
    Press(kButton_Up);
    assert(Shows(Screen, "[\xE6\x9B\xB2]") && Shows(Screen, "START erases this one"));
    Press(kButton_Right);
    Press(kButton_Up);
    assert(Shows(Screen, JP "[A]"));
    Press(kButton_B);
    assert(Renames == 0);
    Press(kButton_A);
    Press(kButton_Up);
    Press(kButton_A);
    assert(Renames == 1 && strcmp(Files[2], JP "A.m3u") == 0);
    // Erase its middle letter: only that one goes.
    Press(kButton_A);
    Press(kButton_Left);
    Press(kButton_Left);
    Press(kButton_Left);
    Erase();
    Press(kButton_A);
    assert(Renames == 2 && strcmp(Files[2], "\xE5\xA4\x9C\xE6\x9B\xB2" "A.m3u") == 0);
    Press(kButton_B);
    Press(kButton_B);

    // Mixed: small letters and Korean both stay.
    snprintf(Files[2], 300, "%s", MIX ".m3u8");
    Press(kButton_A);
    OpenRename(MIX);
    Press(kButton_Right);
    Shot("p-mixed");
    Press(kButton_Up);
    Press(kButton_A);
    assert(strcmp(Files[2], MIX "A.m3u8") == 0);
    Press(kButton_B);
    Press(kButton_B);

    // A Mac's name: letter and accent are one here, changed or erased together.
    snprintf(Files[2], 300, "%s", MAC ".m3u8");
    Press(kButton_A);
    assert(Shows(Screen, "Beyonc\xC3\xA9"));
    OpenRename(MAC);
    Press(kButton_Left);
    assert(Shows(Screen, "Beyonc[\xC3\xA9]"));
    Shot("p-mac");
    Press(kButton_Up);
    assert(Shows(Screen, "Beyonc[\xC3\xA9]") && Shows(Screen, "START erases this one"));
    Press(kButton_Left);
    assert(Shows(Screen, "Beyon[c]\xC3\xA9"));
    Press(kButton_Right);
    Erase();
    Press(kButton_Up);
    Press(kButton_A);
    assert(strcmp(Files[2], "BeyoncA.m3u8") == 0);
    Press(kButton_B);
    Press(kButton_B);

    // A long one: the part around the cursor shows; it can be shortened, not grown.
    Press(kButton_A);
    OpenRename(Long);
    assert(Shows(Screen, "..."));
    Shot("p-long");
    for (int k = 0; k < 60; ++k) Press(kButton_Left);
    assert(Shows(Screen, "[\xE5\xA4\x9C]"));
    Shot("p-long-start");
    for (int k = 0; k < 60; ++k) Press(kButton_Right);
    Erase();
    Press(kButton_Up);                                                   // still too long to add to
    Press(kButton_A);
    Long[strlen(Long) - 3] = '\0';
    char Want[220];
    snprintf(Want, sizeof(Want), "%s.m3u8", Long);
    assert(strcmp(Files[3], Want) == 0);
    puts("PASS: computer-made playlist names are listed, shown and kept while renaming");
    return 0;
}
