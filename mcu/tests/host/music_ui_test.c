// MUSIC tab: song lists and MUSIC MODE with tag titles in the name font
// (accents, Japanese, Korean). Renders to PPM when CHROMATIC_TEST_RENDER_DIR
// is set.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "osd_shared.h"
#include "audio_ui.h"
#include "tab_shared.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// Pieces of the firmware the MUSIC tab calls that this test doesn't need.
static bool Visible = true;
bool OSD_IsVisible(void) { return Visible; }
void Brightness_SetScreenOff(bool Off) { (void)Off; }
bool Brightness_IsScreenOff(void) { return false; }
uint16_t Button_GetHeld(void) { return 0; }
static TickType_t Ticks = 1000;
TickType_t xTaskGetTickCount(void) { return Ticks += 10; }

static const char *Names[] = {"Live", "01_yoru.mp3", "02 Kaibutsu.mp3", "03.mp3", "04.mp3", "Untagged_Song_Name.mp3"};
static const char *Titles[] = {NULL, "夜に駆ける", "怪物 (Monster)", "봄날 – Spring Day", "Déjà Vu “Café” ¡Olé! ¿Qué?", NULL};
static int LibOpens, LibCloses, TitleReleases;
static esp_err_t OpenLibrary(size_t *pCount) { ++LibOpens; *pCount = 6; return ESP_OK; }
static const char *NameAt(size_t Index) { return Index < 6 ? Names[Index] : NULL; }
static const char *TitleAt(size_t Index) { return Index < 6 ? Titles[Index] : NULL; }
static bool IsDirectory(size_t Index) { return Index == 0; }
static bool AtRoot(void) { return true; }
static void CloseLibrary(void) { ++LibCloses; }
static void ReleaseSongTitles(void) { ++TitleReleases; }
static const char *CatalogDir(void) { return "/sdcard/MUSIC/YOASOBI"; }
static uint8_t SavedCount;
static int ConnectedTo = -1, Forgot = -1;
static const char *const kSaved[] = { "AirPods", "SUBARU", "Living room speaker" };
static void GetBtStatus(AudioUIBtStatus_t *p)
{
    memset(p, 0, sizeof(*p));
    p->NumSaved = SavedCount;
    p->HasSaved = SavedCount > 0;
    if (SavedCount > 0) { p->Power = kAudioUI_BtOn; p->Link = kAudioUI_LinkConnected; p->Generation = 100 + SavedCount; }
}
static bool GetSavedName(uint8_t Index, char Name[kAudioUI_NameLength])
{
    if (Index >= SavedCount) return false;
    snprintf(Name, kAudioUI_NameLength, "%s", kSaved[Index]);
    return true;
}
static void ConnectSavedAt(uint8_t Index) { ConnectedTo = Index; }
static void ForgetSavedAt(uint8_t Index) { Forgot = Index; }
static AudioUIMusicStatus_t Music;
static void GetMusicStatus(AudioUIMusicStatus_t *p) { *p = Music; }
static bool GetShuffle(void) { return false; }
static int SoundCheck = 1;
static bool Mono;
static int Eq;
static uint16_t Speed = 100;
static const char *const kEqNames[] = {"OFF", "BASS", "TREBLE", "VOCAL", "BASS+TREBLE"};
static const char *const kCheckNames[] = {"OFF", "MUSIC+GAME", "MUSIC ONLY"};
static int GetSoundCheck(void) { return SoundCheck; }
static void SetSoundCheck(int m) { SoundCheck = m; }
static const char *SoundCheckName(int m) { return m >= 0 && m < 3 ? kCheckNames[m] : NULL; }
static int GetEq(void) { return Eq; }
static void SetEq(int e) { Eq = e; }
static const char *EqName(int e) { return e >= 0 && e < 5 ? kEqNames[e] : NULL; }
static bool GetMono(void) { return Mono; }
static void SetMono(bool On) { Mono = On; }
static uint16_t GetSpeed(void) { return Speed; }
static void SetSpeed(uint16_t p) { Speed = p; }

static lv_color_t Frame[160 * 144], Buffer[160 * 144];
static void Flush(lv_disp_drv_t *pDrv, const lv_area_t *pArea, lv_color_t *pPixels)
{
    for (int y = pArea->y1; y <= pArea->y2; ++y)
        for (int x = pArea->x1; x <= pArea->x2; ++x)
            Frame[y * 160 + x] = *pPixels++;
    lv_disp_flush_ready(pDrv);
}

static void Snapshot(const char *Name)
{
    lv_refr_now(NULL);
    const char *Dir = getenv("CHROMATIC_TEST_RENDER_DIR");
    if (Dir == NULL) return;
    char Path[512];
    snprintf(Path, sizeof(Path), "%s/%s.ppm", Dir, Name);
    FILE *pFile = fopen(Path, "wb");
    assert(pFile);
    fprintf(pFile, "P6\n160 144\n255\n");
    for (int i = 0; i < 160 * 144; ++i)
    {
        const uint32_t c = lv_color_to32(Frame[i]);
        const unsigned char Rgb[3] = {(c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF};
        fwrite(Rgb, 1, 3, pFile);
    }
    fclose(pFile);
}

static lv_obj_t *Text(lv_obj_t *pObj, const char *Value)
{
    lv_obj_update_layout(pObj);     // LONG_DOT labels shorten their text until laid out
    if (lv_obj_check_type(pObj, &lv_label_class) && !lv_obj_has_flag(pObj, LV_OBJ_FLAG_HIDDEN) &&
        strcmp(lv_label_get_text(pObj), Value) == 0) return pObj;
    for (uint32_t i = 0; i < lv_obj_get_child_cnt(pObj); ++i)
    {
        lv_obj_t *pFound = Text(lv_obj_get_child(pObj, i), Value);
        if (pFound != NULL) return pFound;
    }
    return NULL;
}

static void Dump(lv_obj_t *pObj)
{
    if (lv_obj_check_type(pObj, &lv_label_class) && !lv_obj_has_flag(pObj, LV_OBJ_FLAG_HIDDEN))
        printf("label y=%d h=%d [%s]\n", (int)lv_obj_get_y(pObj), (int)lv_obj_get_height(pObj), lv_label_get_text(pObj));
    for (uint32_t i = 0; i < lv_obj_get_child_cnt(pObj); ++i) Dump(lv_obj_get_child(pObj, i));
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
    lv_obj_t *Screen = lv_scr_act();
    lv_obj_set_style_bg_color(Screen, lv_color_hex(0x000000), 0);

    const AudioUIBackend_t Backend = {
        .GetBtStatus = GetBtStatus, .GetMusicStatus = GetMusicStatus,
        .OpenLibrary = OpenLibrary, .NameAt = NameAt, .TitleAt = TitleAt, .IsDirectory = IsDirectory,
        .AtRoot = AtRoot, .CloseLibrary = CloseLibrary, .ReleaseSongTitles = ReleaseSongTitles, .CatalogDir = CatalogDir, .GetShuffle = GetShuffle,
        .GetSavedName = GetSavedName, .ConnectSavedAt = ConnectSavedAt, .ForgetSavedAt = ForgetSavedAt,
        .GetSoundCheck = GetSoundCheck, .SetSoundCheck = SetSoundCheck, .SoundCheckName = SoundCheckName, .GetEq = GetEq, .SetEq = SetEq,
        .EqName = EqName, .GetMono = GetMono, .SetMono = SetMono, .GetSpeed = GetSpeed, .SetSpeed = SetSpeed,
    };
    AudioUI_RegisterBackend(&Backend);
    Tab_DrawCtx_t Ctx = {.pScreen = Screen, .AccentColor = lv_color_hex(0x33ccff)};

    AudioUI_Draw(&Ctx);
    for (int k = 0; k < 4; ++k) AudioUI_OnButton(kButton_Down, kButtonState_Pressed, NULL);   // MUSIC
    AudioUI_OnButton(kButton_A, kButtonState_Pressed, NULL);
    AudioUI_Draw(&Ctx);
    AudioUI_Draw(&Ctx);
    if (getenv("DUMP")) { lv_obj_update_layout(Screen); Dump(Screen); }
    assert(Text(Screen, "[Live]"));
    assert(Text(Screen, "夜に駆ける"));
    assert(Text(Screen, "봄날 – Spring Day"));
    Snapshot("music-library");
    for (int k = 0; k < 4; ++k) AudioUI_OnButton(kButton_Down, kButtonState_Pressed, NULL);
    AudioUI_Draw(&Ctx);
    Snapshot("music-library-accents");
    {
        // The highlighted long title scrolls, and keeps scrolling through
        // redraws (the music status changes every second): setting a label
        // again, or restyling it, would restart its scroll every time.
        lv_obj_t *pLabel = Text(Screen, "Déjà Vu “Café” ¡Olé! ¿Qué?");
        assert(pLabel && lv_label_get_long_mode(pLabel) == LV_LABEL_LONG_SCROLL_CIRCULAR);
        lv_anim_t *pAnim = lv_anim_get(pLabel, NULL);
        assert(pAnim != NULL);              // it's too long: it scrolls
        // ...after a moment, and with a pause each time round.
        assert(pAnim->act_time == -kOSD_ScrollStartDelay_ms && pAnim->repeat_delay == kOSD_ScrollPause_ms);
        assert(((lv_label_t *)pLabel)->offset.x == 0);
        pAnim->act_time = 777;
        ++Music.Generation; AudioUI_Draw(&Ctx);      // e.g. a second of music played
        ++Music.Generation; AudioUI_Draw(&Ctx);
        pAnim = lv_anim_get(pLabel, NULL);
        assert(pAnim != NULL && pAnim->act_time == 777);

        // As on the console: LVGL runs (its clock in milliseconds: the
        // firmware used to feed it microseconds, and the scroll looped
        // between frames), the menu draws every 20 ms, and the music status
        // changes every second. After 4 s the name has moved.
        for (int Ms = 0; Ms < 4000; Ms += 20)
        {
            lv_tick_inc(20);
            lv_timer_handler();
            if (Ms % 1000 == 0) ++Music.Generation;
            AudioUI_Draw(&Ctx);
        }
        pAnim = lv_anim_get(pLabel, NULL);
        printf("scroll after 4 s: act_time %ld ms, offset %d px\n", (long)(pAnim ? pAnim->act_time : -1),
               (int)((lv_label_t *)pLabel)->offset.x);
        // (With the old clock the loop ends within each frame: act_time 0, and
        // the offset is the loop's end, which looks just like its start.)
        assert(pAnim != NULL && pAnim->act_time > 0 && ((lv_label_t *)pLabel)->offset.x < -20 &&
               ((lv_label_t *)pLabel)->offset.x != pAnim->end_value);
    }
    AudioUI_OnButton(kButton_Down, kButtonState_Pressed, NULL);
    AudioUI_Draw(&Ctx);
    if (getenv("DUMP")) { lv_obj_update_layout(Screen); Dump(Screen); }
    assert(Text(Screen, "Untagged Song Name"));      // file name: no extension, '_' as space

    // Menu closed for a while (a game): the list is freed, then read again
    // with the cursor where it was.
    const int Opens = LibOpens;
    Visible = false;
    AudioUI_Draw(&Ctx);
    assert(LibCloses == 0);
    Ticks += 3100;
    AudioUI_Draw(&Ctx);
    assert(LibCloses == 1 && TitleReleases == 1);
    Ticks += 5000;
    AudioUI_Draw(&Ctx);
    assert(LibCloses == 1 && TitleReleases == 1);     // once per closing
    Visible = true;
    AudioUI_Draw(&Ctx);
    assert(LibOpens == Opens + 1);
    assert(Text(Screen, "6/6  A: PLAY  START: ADD TO PLAYLIST"));
    assert(Text(Screen, "Untagged Song Name"));

    Music.State = kAudioUI_MusicPlaying;
    snprintf(Music.Title, sizeof(Music.Title), "%s", "怪物 (Monster)");
    snprintf(Music.Artist, sizeof(Music.Artist), "%s", "YOASOBI");
    snprintf(Music.Album, sizeof(Music.Album), "%s", "THE BOOK 2 — 初回盤");
    snprintf(Music.Source, sizeof(Music.Source), "%s", "YOASOBI");
    Music.Track = 2; Music.TrackCount = 12; Music.Elapsed_s = 83; Music.Duration_s = 245; Music.Generation = 5;
    AudioUI_OpenMusicMode();
    AudioUI_Draw(&Ctx);
    assert(Text(Screen, "怪物 (Monster)") && Text(Screen, "YOASOBI") && Text(Screen, "FROM YOASOBI"));
    Snapshot("music-mode");

    snprintf(Music.Title, sizeof(Music.Title), "%s", "Señorita – Ça va? Ünïcødé");
    Music.Artist[0] = '\0';
    snprintf(Music.Album, sizeof(Music.Album), "%s", "방탄소년단 2집");
    Music.Generation = 6;
    AudioUI_Draw(&Ctx);
    assert(Text(Screen, "방탄소년단 2집") && Text(Screen, "FROM YOASOBI"));
    Snapshot("music-mode-no-artist");
    // Look-alikes that download tools put in tags, and emoji: shown as what
    // they stand for (the font has no glyph for them).
    snprintf(Music.Album, sizeof(Music.Album), "%s", "Formula of Love: O+T=\xCB\x82" "3 \xE2\x9D\xA4\xEF\xB8\x8F");
    snprintf(Music.Title, sizeof(Music.Title), "%s", "\xE2\x80\xB9SCIENTIST\xE2\x80\xBA\xE2\x80\x8B");
    Music.Generation = 8;
    AudioUI_Draw(&Ctx);
    assert(Text(Screen, "Formula of Love: O+T=<3 \xE2\x99\xA5"));
    assert(Text(Screen, "<SCIENTIST>"));
    Snapshot("music-mode-lookalikes");

    // The AUDIO tab's first screen: the playing song in the hint line.
    AudioUI_OnTransition(NULL);
    AudioUI_Draw(&Ctx);
    for (int k = 0; k < 3; ++k) AudioUI_OnButton(kButton_Up, kButtonState_Pressed, NULL);     // MUSIC row
    Music.Generation = 7;
    AudioUI_Draw(&Ctx);
    if (getenv("DUMP")) { lv_obj_update_layout(Screen); Dump(Screen); }
    assert(Text(Screen, "▶ 1:23  <SCIENTIST>"));
    Snapshot("audio-root-playing");

    // SAVED DEVICES: the remembered Bluetooth devices, current first.
    SavedCount = 3;
    for (int k = 0; k < 2; ++k) AudioUI_OnButton(kButton_Down, kButtonState_Pressed, NULL);   // DEVICE -> SAVED DEVICES
    AudioUI_Draw(&Ctx);
    assert(Text(Screen, "SAVED DEVICES") && Text(Screen, "3"));
    AudioUI_OnButton(kButton_A, kButtonState_Pressed, NULL);
    AudioUI_Draw(&Ctx);
    if (getenv("DUMP")) { lv_obj_update_layout(Screen); Dump(Screen); }
    assert(Text(Screen, "AirPods") && Text(Screen, "SUBARU") && Text(Screen, "Living room speaker"));
    assert(Text(Screen, "CONNECTED   START: FORGET   B: BACK"));
    Snapshot("audio-saved-devices");
    AudioUI_OnButton(kButton_Down, kButtonState_Pressed, NULL);
    AudioUI_Draw(&Ctx);
    assert(Text(Screen, "A: CONNECT   START: FORGET   B: BACK"));
    AudioUI_OnButton(kButton_A, kButtonState_Pressed, NULL);
    assert(ConnectedTo == 1 && Forgot == -1);
    AudioUI_OnButton(kButton_B, kButtonState_Pressed, NULL);
    AudioUI_Draw(&Ctx);
    assert(Text(Screen, "SAVED DEVICES"));

    // SOUND: sound check, equalizer presets, mono, speed. LEFT/RIGHT stay on the tab.
    for (int k = 0; k < 9; ++k) AudioUI_OnButton(kButton_Down, kButtonState_Pressed, NULL);   // SAVED DEVICES -> SOUND
    AudioUI_Draw(&Ctx);
    if (getenv("DUMP")) { lv_obj_update_layout(Screen); Dump(Screen); }
    assert(Text(Screen, "SOUND"));     // (the hint line still shows the CONNECTING toast)
    AudioUI_OnButton(kButton_A, kButtonState_Pressed, NULL);
    assert(AudioUI_ClaimedButtons() != 0);
    AudioUI_OnButton(kButton_Right, kButtonState_Pressed, NULL);                    // SOUND CHECK: MUSIC ONLY
    assert(SoundCheck == 2);
    AudioUI_OnButton(kButton_Right, kButtonState_Pressed, NULL);                    // OFF
    AudioUI_OnButton(kButton_Left, kButtonState_Pressed, NULL);                     // MUSIC ONLY
    AudioUI_OnButton(kButton_Left, kButtonState_Pressed, NULL);                     // MUSIC+GAME
    assert(SoundCheck == 1);
    AudioUI_OnButton(kButton_Down, kButtonState_Pressed, NULL);                     // EQUALIZER
    AudioUI_OnButton(kButton_Right, kButtonState_Pressed, NULL);
    AudioUI_OnButton(kButton_Right, kButtonState_Pressed, NULL);
    assert(Eq == 2);
    AudioUI_OnButton(kButton_Left, kButtonState_Pressed, NULL);
    for (int k = 0; k < 3; ++k) AudioUI_OnButton(kButton_Right, kButtonState_Pressed, NULL);
    assert(Eq == 4);
    AudioUI_OnButton(kButton_Down, kButtonState_Pressed, NULL);                     // MONO
    AudioUI_OnButton(kButton_A, kButtonState_Pressed, NULL);
    assert(Mono);
    AudioUI_OnButton(kButton_Down, kButtonState_Pressed, NULL);                     // SPEED
    for (int k = 0; k < 7; ++k) AudioUI_OnButton(kButton_Right, kButtonState_Pressed, NULL);
    assert(Speed == 135);
    AudioUI_Draw(&Ctx);
    if (getenv("DUMP")) { lv_obj_update_layout(Screen); Dump(Screen); }
    assert(Text(Screen, "SOUND CHECK") && Text(Screen, "MUSIC+GAME") && Text(Screen, "BASS+TREBLE") && Text(Screen, "1.35X"));
    Snapshot("audio-sound");
    AudioUI_OnButton(kButton_Up, kButtonState_Pressed, NULL);
    AudioUI_OnButton(kButton_Up, kButtonState_Pressed, NULL);
    AudioUI_Draw(&Ctx);
    Snapshot("audio-sound-eq");
    AudioUI_OnButton(kButton_Down, kButtonState_Pressed, NULL);
    AudioUI_OnButton(kButton_Down, kButtonState_Pressed, NULL);
    AudioUI_OnButton(kButton_A, kButtonState_Pressed, NULL);                        // SPEED back to normal
    assert(Speed == 100);
    AudioUI_OnButton(kButton_B, kButtonState_Pressed, NULL);
    assert(AudioUI_ClaimedButtons() == 0);
    AudioUI_Draw(&Ctx);
    assert(Text(Screen, "BASS+TREBLE"));        // the root row shows what's unusual
    Snapshot("audio-root-sound");
    puts("PASS: music lists and MUSIC MODE in the name font; saved devices; SOUND screen");
    return 0;
}
