// MUSIC tab: song lists and MUSIC MODE with tag titles in the name font
// (accents, Japanese, Korean). Renders to PPM when CHROMATIC_TEST_RENDER_DIR
// is set.
#include <assert.h>
#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "lvgl.h"
#include "osd_shared.h"
#include "audio_ui.h"
#include "lang.h"
#include "tab_shared.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// Pieces of the firmware the MUSIC tab calls that this test doesn't need.
static bool Visible = true;
bool OSD_IsVisible(void) { return Visible; }
void Brightness_SetScreenOff(bool Off) { (void)Off; }
bool Brightness_IsScreenOff(void) { return false; }
uint16_t Button_GetHeld(void);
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
    if (SavedCount > 0) { p->Power = kAudioUI_BtOn; p->Link = kAudioUI_LinkConnected; p->Generation = 100 + SavedCount;     if (SavedCount) snprintf(p->SavedName, sizeof(p->SavedName), "%s", "AirPods");
}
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
static bool ShuffleSetting, AutoPause;
static uint16_t Held;
static int QueueSets, FolderShuffles, PlaylistShuffles;
static char ShuffledDir[300];
static bool GetShuffle(void) { return ShuffleSetting; }
static void SetShuffle(bool On) { ShuffleSetting = On; }
static void SetQueueShuffle(bool On);
// Artists: three, the first with two albums. Then songs.
static int BrView = -1, BrLevel, BrPlays, BrShuffles, BrReleases, BrOpens, BrState = kAudioUI_BrowseReady;
static uint32_t BrDone;
static esp_err_t BrError;
static size_t BrPlayed, BrCount = 7;
static void BrowseOpen(AudioUIBrowse_t View) { BrView = View; BrLevel = View == kAudioUI_BrowseSongs ? 2 : 0; ++BrOpens; }
static AudioUIBrowseState_t BrowseState(uint32_t *pDone, uint32_t *pTotal, esp_err_t *pError) { *pDone = BrDone; *pTotal = 299; *pError = BrError; return BrState; }
static size_t BrowseCount(void) { return BrState != kAudioUI_BrowseReady ? 0 : BrLevel == 0 ? BrCount : BrLevel == 1 ? 3 : 5; }
static bool BrowseRow(size_t Index, char *pName, size_t Size, uint32_t *pSongs)
{
    static const char *const kArtists[] = {"The Beatles", "Daft Punk", "TWICE", "YOASOBI", "방탄소년단", "Michael Giacchino & the Orchestra", "No artist"};
    static const uint32_t kSongs[] = {213, 28, 104, 17, 88, 1204, 3};
    static const char *const kAlbums[] = {"All Songs", "Formula of Love: O+T=<3", "Eyes Wide Open"};
    *pSongs = BrLevel == 0 ? kSongs[Index % 7] : BrLevel == 1 ? (uint32_t)(24 - Index * 5) : 0;
    snprintf(pName, Size, "%s", BrLevel == 0 ? kArtists[Index % 7] : BrLevel == 1 ? kAlbums[Index] : Index == 0 ? "The Feels" : Titles[Index]);
    return true;
}
static void BrowseArtist(size_t Index, char *pName, size_t Size) { snprintf(pName, Size, "%s", BrView == kAudioUI_BrowseSongs ? "YOASOBI" : ""); }
static bool BrowseIsSongs(void) { return BrLevel == 2; }
static esp_err_t BrowseEnter(size_t Index) { ++BrLevel; return ESP_OK; }
static bool BrowseBack(size_t *pSelected) { if (BrLevel == 0 || BrView == kAudioUI_BrowseSongs) return false; --BrLevel; *pSelected = 2; return true; }
static size_t BrowseJump(size_t Index, bool Forward) { return Forward ? Index + 3 : 0; }
static esp_err_t BrowsePlay(size_t Index, bool Shuffle, size_t *pSongs) { BrPlayed = Index; *pSongs = 104; ++*(Shuffle ? &BrShuffles : &BrPlays); return ESP_OK; }
static esp_err_t BrowseSongPath(size_t Index, char *pPath, size_t Size) { snprintf(pPath, Size, "/sdcard/MUSIC/YOASOBI/song%u.mp3", (unsigned)Index); return ESP_OK; }
static void BrowseRelease(void) { ++BrReleases; }
static AudioUIQuiz_t Quiz;
static int QuizStarts, QuizStops, QuizNexts, QuizPauses, QuizAnswered;
static void SetQuiz(AudioUIQuizState_t State) { Quiz.State = State; ++Quiz.Generation; }
static void QuizStart(void) { ++QuizStarts; memset(&Quiz, 0, offsetof(AudioUIQuiz_t, Generation)); Quiz.Rounds = 10; Quiz.Right = Quiz.Picked = -1; SetQuiz(kAudioUI_QuizLibrary); }
static const AudioUIQuiz_t *QuizUpdate(void) { return &Quiz; }
static void QuizAnswer(int Choice) { QuizAnswered = Choice; }
static void QuizNext(void) { ++QuizNexts; }
static void QuizPause(void) { ++QuizPauses; }
static void QuizStop(void) { ++QuizStops; Quiz.State = kAudioUI_QuizOff; }
static int Repeat;
static int GetRepeat(void) { return Repeat; }
static void SetRepeat(int Mode) { Repeat = Mode; ++Music.Generation; }
static int BrSwaps;
static esp_err_t BrSwapResult;
static bool BrowseCanSwapName(void) { return BrView == kAudioUI_BrowseArtists && BrLevel == 0; }
static esp_err_t BrowseSwapName(size_t Index, char *pSort, size_t Size) { ++BrSwaps; snprintf(pSort, Size, "Swift, Taylor"); return BrSwapResult; }
static esp_err_t RefreshPlaylists(size_t *pCount) { *pCount = 1; return ESP_OK; }
static const char *PlaylistName(size_t Index) { return Index == 0 ? "Bus" : NULL; }
static size_t PlaylistSongCount(size_t Index) { return 4; }
static char AddedPath[300];
static esp_err_t AddToPlaylist(size_t Index, const char *pPath, bool Folder, size_t *pAdded) { snprintf(AddedPath, sizeof(AddedPath), "%s", pPath); *pAdded = 1; return ESP_OK; }
static void Press(Button_t Button, int Times, void *pCtx) { while (Times-- > 0) AudioUI_OnButton(Button, kButtonState_Pressed, NULL); AudioUI_Draw(pCtx); }
static void Click(Button_t Button, void *pCtx);

static bool GetAutoPause(void) { return AutoPause; }
static void SetAutoPause(bool On) { AutoPause = On; }
static esp_err_t ShuffleFolder(const char *pDir, size_t *pSongs)
{
    ++FolderShuffles; snprintf(ShuffledDir, sizeof(ShuffledDir), "%s", pDir ? pDir : "(all)"); *pSongs = 12;
    return ESP_OK;
}
static int SoundCheck = 1;
static bool Mono;
static int Eq;
static uint16_t Speed = 1000;
static const char *const kEqNames[] = {"Off", "Bass", "Treble", "Vocal", "Bass+Treble"};
static const char *const kCheckNames[] = {"Off", "Music+Game", "Music only"};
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

static void SetQueueShuffle(bool On) { ++QueueSets; Music.Shuffle = On; ++Music.Generation; }
static void Click(Button_t Button, void *pCtx)
{
    Held = (uint16_t)(1u << Button); AudioUI_Draw(pCtx); Ticks += 100;
    Held = 0; AudioUI_Draw(pCtx); Ticks += 100; AudioUI_Draw(pCtx);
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
        .AtRoot = AtRoot, .CloseLibrary = CloseLibrary, .ReleaseSongTitles = ReleaseSongTitles, .CatalogDir = CatalogDir, .GetShuffle = GetShuffle, .SetShuffle = SetShuffle, .SetQueueShuffle = SetQueueShuffle,
        .GetAutoPause = GetAutoPause, .SetAutoPause = SetAutoPause, .ShuffleFolder = ShuffleFolder,
        .GetSavedName = GetSavedName, .ConnectSavedAt = ConnectSavedAt, .ForgetSavedAt = ForgetSavedAt,
        .GetSoundCheck = GetSoundCheck, .SetSoundCheck = SetSoundCheck, .SoundCheckName = SoundCheckName, .GetEq = GetEq, .SetEq = SetEq,
        .BrowseOpen = BrowseOpen, .BrowseState = BrowseState, .BrowseCount = BrowseCount, .BrowseRow = BrowseRow, .BrowseArtist = BrowseArtist,
        .BrowseIsSongs = BrowseIsSongs, .BrowseEnter = BrowseEnter, .BrowseBack = BrowseBack, .BrowseJump = BrowseJump,
        .BrowsePlay = BrowsePlay, .BrowseSongPath = BrowseSongPath, .BrowseCanSwapName = BrowseCanSwapName, .BrowseSwapName = BrowseSwapName, .BrowseRelease = BrowseRelease,
        .GetRepeat = GetRepeat, .SetRepeat = SetRepeat,
        .QuizStart = QuizStart, .QuizUpdate = QuizUpdate, .QuizAnswer = QuizAnswer, .QuizNext = QuizNext, .QuizPause = QuizPause, .QuizStop = QuizStop,
        .RefreshPlaylists = RefreshPlaylists, .PlaylistName = PlaylistName, .PlaylistSongCount = PlaylistSongCount, .AddToPlaylist = AddToPlaylist,
        .EqName = EqName, .GetMono = GetMono, .SetMono = SetMono, .GetSpeed = GetSpeed, .SetSpeed = SetSpeed,
    };
    AudioUI_RegisterBackend(&Backend);
    Tab_DrawCtx_t Ctx = {.pScreen = Screen, .AccentColor = lv_color_hex(0x33ccff)};

    AudioUI_Draw(&Ctx);
    assert(Text(Screen, "Play/Pause") && Text(Screen, "Now Playing") && Text(Screen, "Stop Music"));
    assert(Text(Screen, "Bluetooth Settings") && Text(Screen, "Off >") && !Text(Screen, "Playback Settings"));
    Snapshot("a-audio-root");
    AudioUI_OnButton(kButton_Up, kButtonState_Pressed, NULL);                       // wraps to Sound
    AudioUI_Draw(&Ctx);
    assert(Text(Screen, "Playback Settings") && !Text(Screen, "Play/Pause"));
    Snapshot("a-audio-root-end");
    AudioUI_OnButton(kButton_Up, kButtonState_Pressed, NULL);
    AudioUI_OnButton(kButton_Up, kButtonState_Pressed, NULL);                       // Music
    AudioUI_OnButton(kButton_A, kButtonState_Pressed, NULL);
    AudioUI_Draw(&Ctx);
    assert(Text(Screen, "Artists") && Text(Screen, "Albums") && Text(Screen, "Songs") && Text(Screen, "Genres") && Text(Screen, "Year"));
    assert(AudioUI_ClaimedButtons() == 0);
    Snapshot("a-menu-music");
    AudioUI_OnButton(kButton_B, kButtonState_Pressed, NULL);
    AudioUI_Draw(&Ctx);
    assert(Text(Screen, "Music") && !Text(Screen, "Artists"));
    AudioUI_OnButton(kButton_A, kButtonState_Pressed, NULL);                        // (cursor stayed on Music)
    AudioUI_OnButton(kButton_A, kButtonState_Pressed, NULL);                        // Artists
    AudioUI_Draw(&Ctx);
    {
        assert(BrOpens == 1 && BrView == kAudioUI_BrowseArtists && AudioUI_ClaimedButtons() != 0);
        assert(Text(Screen, "The Beatles") && Text(Screen, "213") && Text(Screen, "방탄소년단") && Text(Screen, "88"));
        Snapshot("browse-artists");
        Press(kButton_Down, 5, &Ctx);
        assert(Text(Screen, "1204"));
        Snapshot("browse-artists-long");
        // Held DOWN goes on by itself, and stops at the end.
        Held = 1u << kButton_Down;
        AudioUI_OnButton(kButton_Up, kButtonState_Pressed, NULL);
        for (int k = 0; k < 5; ++k) AudioUI_OnButton(kButton_Up, kButtonState_Pressed, NULL);
        AudioUI_OnButton(kButton_Down, kButtonState_Pressed, NULL);
        for (int k = 0; k < 400; ++k) AudioUI_Draw(&Ctx);
        assert(Text(Screen, "No artist") && !Text(Screen, "The Beatles"));
        Held = 0;
        Press(kButton_Up, 4, &Ctx);
        for (int k = 0; k < 100; ++k) AudioUI_Draw(&Ctx);       // let go: stays
        // START on an artist: by first or last name.
        BrSwapResult = ESP_ERR_NOT_SUPPORTED;
        Click(kButton_Start, &Ctx);
        assert(BrSwaps == 1 && Text(Screen, "No other way to sort it"));
        BrSwapResult = ESP_OK;
        Click(kButton_Start, &Ctx);
        assert(BrSwaps == 2 && Text(Screen, "Sorted as Swift, Taylor"));
        Snapshot("browse-swapped");
        Ticks += 5000; AudioUI_Draw(&Ctx);
        Snapshot("browse-artists-hint");
        Press(kButton_A, 1, &Ctx);                                                  // an artist
        assert(Text(Screen, "All Songs") && Text(Screen, "Eyes Wide Open") && Text(Screen, "19"));
        Snapshot("browse-albums-of");
        Click(kButton_Start, &Ctx);                                                 // (not for an album)
        assert(Text(Screen, "All Songs") && BrSwaps == 2);
        Click(kButton_Select, &Ctx);
        assert(BrShuffles == 1 && BrPlayed == 0);
        Press(kButton_B, 1, &Ctx);                                                  // back from Now Playing
        Press(kButton_Down, 1, &Ctx);
        Press(kButton_A, 1, &Ctx);
        assert(Text(Screen, "The Feels") && Text(Screen, "夜に駆ける"));
        Snapshot("browse-songs");
        Press(kButton_Right, 1, &Ctx);
        Press(kButton_A, 1, &Ctx);
        assert(BrPlays == 1 && BrPlayed == 3);
        Press(kButton_B, 1, &Ctx);
        // START: into a playlist, and back to the same list.
        for (int k = 0; k < 300; ++k) AudioUI_Draw(&Ctx);
        Click(kButton_Start, &Ctx);
        assert(Text(Screen, "Bus"));
        Press(kButton_Down, 1, &Ctx);
        Press(kButton_A, 1, &Ctx);
        assert(strcmp(AddedPath, "/sdcard/MUSIC/YOASOBI/song3.mp3") == 0 && Text(Screen, "The Feels"));
        // Menu closed for a while: the RAM is freed, the place kept.
        Visible = false;
        AudioUI_Draw(&Ctx);
        const int Released = BrReleases;
        Ticks += 3100;
        AudioUI_Draw(&Ctx);
        assert(BrReleases == Released + 1);
        Visible = true;
        AudioUI_Draw(&Ctx);
        assert(Text(Screen, "The Feels"));
        Press(kButton_B, 2, &Ctx);
        assert(Text(Screen, "The Beatles"));
        Press(kButton_B, 1, &Ctx);
        assert(Text(Screen, "Artists") && AudioUI_ClaimedButtons() == 0);

        // New songs being read: progress, and errors.
        BrState = kAudioUI_BrowseChecking;
        Press(kButton_Down, 2, &Ctx);
        Press(kButton_A, 1, &Ctx);
        assert(BrView == kAudioUI_BrowseSongs && Text(Screen, "Looking for new songs..."));
        BrState = kAudioUI_BrowseReading; BrDone = 120;
        AudioUI_Draw(&Ctx);
        assert(Text(Screen, "Reading songs...\n\n120/299"));
        Snapshot("browse-reading");
        BrDone = 121;
        AudioUI_Draw(&Ctx);
        assert(Text(Screen, "Reading songs...\n\n120/299"));      // (not on every song)
        for (int k = 0; k < 30; ++k) AudioUI_Draw(&Ctx);
        assert(Text(Screen, "Reading songs...\n\n121/299"));
        BrState = kAudioUI_BrowseReady;
        AudioUI_Draw(&Ctx);
        assert(Text(Screen, "The Feels"));
        Snapshot("browse-all-songs");
        BrState = kAudioUI_BrowseFailed; BrError = ESP_ERR_NO_MEM;
        AudioUI_Draw(&Ctx);
        assert(Text(Screen, "Not enough memory"));
        const int Again = BrOpens;
        Press(kButton_A, 1, &Ctx);
        assert(BrOpens == Again + 1);
        BrState = kAudioUI_BrowseEmpty;
        AudioUI_Draw(&Ctx);
        Press(kButton_B, 1, &Ctx);
        assert(Text(Screen, "Songs"));
        BrState = kAudioUI_BrowseReady;
        for (int k = 0; k < 300; ++k) AudioUI_Draw(&Ctx);
    }
    Press(kButton_Down, 3, &Ctx);                                                   // Folders
    assert(Text(Screen, "Folders"));
    Snapshot("a-menu-music-2");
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
    const int Opens = LibOpens, Freed = TitleReleases;
    Visible = false;
    AudioUI_Draw(&Ctx);
    assert(LibCloses == 0);
    Ticks += 3100;
    AudioUI_Draw(&Ctx);
    assert(LibCloses == 1 && TitleReleases == Freed + 1);
    Ticks += 5000;
    AudioUI_Draw(&Ctx);
    assert(LibCloses == 1 && TitleReleases == Freed + 1);     // once per closing
    Visible = true;
    AudioUI_Draw(&Ctx);
    assert(LibOpens == Opens + 1);
    assert(Text(Screen, "6/6  A: Play  SELECT: Shuffle folder  START: Add to playlist"));
    assert(Text(Screen, "Untagged Song Name"));

    Music.State = kAudioUI_MusicPlaying;
    snprintf(Music.Title, sizeof(Music.Title), "%s", "怪物 (Monster)");
    snprintf(Music.Artist, sizeof(Music.Artist), "%s", "YOASOBI");
    snprintf(Music.Album, sizeof(Music.Album), "%s", "THE BOOK 2 — 初回盤");
    snprintf(Music.Source, sizeof(Music.Source), "%s", "YOASOBI");
    Music.Track = 2; Music.TrackCount = 12; Music.Elapsed_s = 83; Music.Duration_s = 245; Music.Generation = 5;
    AudioUI_OpenMusicMode();
    AudioUI_Draw(&Ctx);
    assert(Text(Screen, "怪物 (Monster)") && Text(Screen, "YOASOBI") && Text(Screen, "From YOASOBI"));
    Snapshot("music-mode");

    snprintf(Music.Title, sizeof(Music.Title), "%s", "Señorita – Ça va? Ünïcødé");
    Music.Artist[0] = '\0';
    snprintf(Music.Album, sizeof(Music.Album), "%s", "방탄소년단 2집");
    Music.Generation = 6;
    AudioUI_Draw(&Ctx);
    assert(Text(Screen, "방탄소년단 2집") && Text(Screen, "From YOASOBI"));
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
    Music.Generation = 7;
    AudioUI_Draw(&Ctx);
    if (getenv("DUMP")) { lv_obj_update_layout(Screen); Dump(Screen); }
    assert(Text(Screen, "▶ 1:23  <SCIENTIST>"));
    Snapshot("audio-root-playing");

    // SAVED DEVICES: the remembered Bluetooth devices, current first.
    SavedCount = 3;
    AudioUI_OnButton(kButton_Down, kButtonState_Pressed, NULL);                     // Music -> Bluetooth
    AudioUI_Draw(&Ctx);
    assert(Text(Screen, "On >") && Text(Screen, "Connected: AirPods"));
    Snapshot("a-audio-connected");
    AudioUI_OnButton(kButton_A, kButtonState_Pressed, NULL);
    AudioUI_Draw(&Ctx);
    assert(Text(Screen, "Pair New") && Text(Screen, "Aggressive") && Text(Screen, "Device") && Text(Screen, "Connected"));
    for (int k = 0; k < 2; ++k) AudioUI_OnButton(kButton_Down, kButtonState_Pressed, NULL);   // Saved Devices
    AudioUI_Draw(&Ctx);
    Snapshot("a-menu-bluetooth");
    assert(Text(Screen, "Saved Devices") && Text(Screen, "3"));
    AudioUI_OnButton(kButton_A, kButtonState_Pressed, NULL);
    AudioUI_Draw(&Ctx);
    if (getenv("DUMP")) { lv_obj_update_layout(Screen); Dump(Screen); }
    assert(Text(Screen, "AirPods") && Text(Screen, "SUBARU") && Text(Screen, "Living room speaker"));
    assert(Text(Screen, "Connected   START: Forget   B: Back"));
    Snapshot("audio-saved-devices");
    AudioUI_OnButton(kButton_Down, kButtonState_Pressed, NULL);
    AudioUI_Draw(&Ctx);
    assert(Text(Screen, "A: Connect   START: Forget   B: Back"));
    AudioUI_OnButton(kButton_A, kButtonState_Pressed, NULL);
    assert(ConnectedTo == 1 && Forgot == -1);
    AudioUI_OnButton(kButton_B, kButtonState_Pressed, NULL);
    AudioUI_Draw(&Ctx);
    assert(Text(Screen, "Saved Devices"));

    // SOUND: sound check, equalizer presets, mono, speed. LEFT/RIGHT stay on the tab.
    AudioUI_OnButton(kButton_B, kButtonState_Pressed, NULL);                        // back to Audio, on Bluetooth
    AudioUI_OnButton(kButton_Down, kButtonState_Pressed, NULL);                     // Sound
    AudioUI_Draw(&Ctx);
    if (getenv("DUMP")) { lv_obj_update_layout(Screen); Dump(Screen); }
    assert(Text(Screen, "Playback Settings"));     // (the hint line still shows the CONNECTING toast)
    AudioUI_OnButton(kButton_A, kButtonState_Pressed, NULL);
    assert(AudioUI_ClaimedButtons() != 0);
    for (int k = 0; k < 2; ++k) AudioUI_OnButton(kButton_Down, kButtonState_Pressed, NULL);   // Game Sound -> Sound Check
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
    assert(Speed == 1175);
    AudioUI_OnButton(kButton_Left, kButtonState_Pressed, NULL);
    assert(Speed == 1150);
    for (int k = 0; k < 40; ++k) AudioUI_OnButton(kButton_Right, kButtonState_Pressed, NULL);
    assert(Speed == 1500);
    for (int k = 0; k < 60; ++k) AudioUI_OnButton(kButton_Left, kButtonState_Pressed, NULL);
    assert(Speed == 750);
    for (int k = 0; k < 11; ++k) AudioUI_OnButton(kButton_Right, kButtonState_Pressed, NULL);
    assert(Speed == 1025);
    AudioUI_Draw(&Ctx);
    if (getenv("DUMP")) { lv_obj_update_layout(Screen); Dump(Screen); }
    assert(Text(Screen, "Sound Check") && Text(Screen, "Music+Game") && Text(Screen, "Bass+Treble") && Text(Screen, "1.025x"));
    Snapshot("audio-sound");
    AudioUI_OnButton(kButton_Up, kButtonState_Pressed, NULL);
    AudioUI_OnButton(kButton_Up, kButtonState_Pressed, NULL);
    AudioUI_Draw(&Ctx);
    Snapshot("audio-sound-eq");
    AudioUI_OnButton(kButton_Down, kButtonState_Pressed, NULL);
    AudioUI_OnButton(kButton_Down, kButtonState_Pressed, NULL);
    AudioUI_OnButton(kButton_A, kButtonState_Pressed, NULL);                        // SPEED back to normal
    assert(Speed == 1000);
    AudioUI_OnButton(kButton_B, kButtonState_Pressed, NULL);
    assert(AudioUI_ClaimedButtons() == 0);
    AudioUI_Draw(&Ctx);
    assert(Text(Screen, "Playback Settings") && !Text(Screen, "Bass+Treble >"));        // the root row shows what's unusual
    Snapshot("audio-root-sound");
    // Auto-Pause: the last row in Playback Settings.
    AudioUI_OnButton(kButton_A, kButtonState_Pressed, NULL);
    AudioUI_OnButton(kButton_Up, kButtonState_Pressed, NULL);
    AudioUI_Draw(&Ctx);
    assert(Text(Screen, "Auto-Pause") && !AutoPause);
    AudioUI_OnButton(kButton_A, kButtonState_Pressed, NULL);
    assert(AutoPause);
    Ticks += 3000; AudioUI_Draw(&Ctx);
    Snapshot("a-playback-settings");
    AudioUI_OnButton(kButton_B, kButtonState_Pressed, NULL);

    // Music > Shuffle All: plays shuffled, the setting stays off. START in
    // Now Playing changes that queue, not the setting.
    AudioUI_OnButton(kButton_Up, kButtonState_Pressed, NULL);
    AudioUI_OnButton(kButton_Up, kButtonState_Pressed, NULL);                       // Music
    AudioUI_OnButton(kButton_A, kButtonState_Pressed, NULL);
    for (int k = 0; k < 7; ++k) AudioUI_OnButton(kButton_Down, kButtonState_Pressed, NULL);
    AudioUI_OnButton(kButton_A, kButtonState_Pressed, NULL);
    assert(FolderShuffles == 1 && strcmp(ShuffledDir, "(all)") == 0 && !ShuffleSetting);
    Music.State = kAudioUI_MusicPlaying; Music.Shuffle = true; ++Music.Generation;
    Ticks += 3000; AudioUI_Draw(&Ctx);
    Click(kButton_Start, &Ctx);
    assert(QueueSets == 1 && !Music.Shuffle && !ShuffleSetting);
    AudioUI_OnButton(kButton_B, kButtonState_Pressed, NULL);                        // back in Music
    AudioUI_OnButton(kButton_Down, kButtonState_Pressed, NULL);
    AudioUI_OnButton(kButton_A, kButtonState_Pressed, NULL);                        // the setting
    AudioUI_Draw(&Ctx);
    assert(ShuffleSetting && QueueSets == 1);
    AudioUI_OnButton(kButton_A, kButtonState_Pressed, NULL);
    assert(!ShuffleSetting);
    // SELECT in the song list: the folder under the cursor, or a song's own.
    for (int k = 0; k < 3; ++k) AudioUI_OnButton(kButton_Up, kButtonState_Pressed, NULL);
    AudioUI_OnButton(kButton_A, kButtonState_Pressed, NULL);
    Ticks += 3000; AudioUI_Draw(&Ctx);
    Snapshot("a-songs");
    Click(kButton_Select, &Ctx);
    printf("shuffled folder: %s\n", ShuffledDir);
    assert(FolderShuffles == 2 && strstr(ShuffledDir, "/Live") != NULL && !ShuffleSetting);
    AudioUI_OnButton(kButton_B, kButtonState_Pressed, NULL);
    AudioUI_OnButton(kButton_Down, kButtonState_Pressed, NULL);
    Click(kButton_Select, &Ctx);
    printf("shuffled folder: %s\n", ShuffledDir);
    assert(FolderShuffles == 3 && strstr(ShuffledDir, "/Live") == NULL);
    AudioUI_OnTransition(NULL);

    // Repeat: a row in Music, and UP in Now Playing.
    static const Lang_t kAllLangs[] = {kLang_English, kLang_German, kLang_French, kLang_Greek, kLang_JapaneseKana, kLang_ChineseSimplified, kLang_Korean};
    for (size_t l = 0; l < sizeof(kAllLangs) / sizeof(kAllLangs[0]); ++l)
    {
        OSD_SetLanguage(kAllLangs[l]);
        char Shot[32];
        Music.State = kAudioUI_MusicStopped; ++Music.Generation;
        Ticks += 3000; AudioUI_Draw(&Ctx);
        Press(kButton_A, 1, &Ctx);                                                  // Music
        Press(kButton_Up, 2, &Ctx);
        assert(Text(Screen, Tr("Repeat")) && Text(Screen, Tr("Off")));
        Press(kButton_A, 1, &Ctx); assert(Repeat == 1 && Text(Screen, Tr("All")));
        snprintf(Shot, sizeof(Shot), "r-menu-%d", (int)l); Snapshot(Shot);
        Music.State = kAudioUI_MusicPlaying; ++Music.Generation;
        Click(kButton_Start, &Ctx);                                                 // Now Playing
        assert(Text(Screen, Tr("Repeat")));
        snprintf(Shot, sizeof(Shot), "r-now-%d", (int)l); Snapshot(Shot);
        Press(kButton_Up, 1, &Ctx); assert(Repeat == 2);
        char One[40]; snprintf(One, sizeof(One), "%s 1", Tr("Repeat")); assert(Text(Screen, One));
        snprintf(Shot, sizeof(Shot), "r-one-%d", (int)l); Snapshot(Shot);
        Press(kButton_Up, 1, &Ctx); assert(Repeat == 0 && !Text(Screen, One));
        Press(kButton_B, 1, &Ctx); Press(kButton_B, 1, &Ctx);
    }

    // Song Quiz: the last row in Music.
    Music.State = kAudioUI_MusicStopped; ++Music.Generation;
    static const Lang_t kLangs[] = {kLang_English, kLang_German, kLang_Greek, kLang_Russian, kLang_JapaneseKana, kLang_ChineseSimplified};
    for (size_t l = 0; l < sizeof(kLangs) / sizeof(kLangs[0]); ++l)
    {
        char Name[40];
        const char *const Prefix = l == 0 ? "en" : l == 1 ? "de" : l == 2 ? "el" : l == 3 ? "ru" : l == 4 ? "kana" : "zh";
#define SHOT(What) (snprintf(Name, sizeof(Name), "q-%s-%s", What, Prefix), Snapshot(Name))
        OSD_SetLanguage(kLangs[l]);
        Ticks += 3000; AudioUI_Draw(&Ctx);
        Press(kButton_A, 1, &Ctx);
        Press(kButton_Up, 1, &Ctx);
        assert(Text(Screen, Tr("Song Quiz")));
        SHOT("0menu");
        const int Starts = QuizStarts, Stops = QuizStops;
        Press(kButton_A, 1, &Ctx);
        assert(QuizStarts == Starts + 1 && AudioUI_ClaimedButtons() != 0);
        Quiz.Library = kAudioUI_BrowseReading; Quiz.Done = 120; Quiz.Total = 299; ++Quiz.Generation;
        AudioUI_Draw(&Ctx); SHOT("1reading");
        SetQuiz(kAudioUI_QuizTooFew); AudioUI_Draw(&Ctx); SHOT("2toofew");
        Quiz.Round = 3; Quiz.Score = 175;
        SetQuiz(kAudioUI_QuizStarting); AudioUI_Draw(&Ctx); SHOT("3ready");
        static const char *const kTitles[] = {"The Feels", "\u591c\u306b\u99c6\u3051\u308b", "Supercalifragilisticexpialidocious (Reprise)", "\u00bfQu\u00e9? \u2013 D\u00e9j\u00e0 Vu", "\ubd04\ub0a0"};
        for (int k = 0; k < 5; ++k) snprintf(Quiz.Titles[k], sizeof(Quiz.Titles[k]), "%s", kTitles[k]);
        Quiz.TimeLeft = 640;
        SetQuiz(kAudioUI_QuizPlaying);
        AudioUI_OnButton(kButton_A, kButtonState_Pressed, NULL);                    // not drawn yet: doesn't count
        assert(QuizAnswered == 0);
        AudioUI_Draw(&Ctx);
        assert(Text(Screen, "The Feels") && Text(Screen, "3/10") && Text(Screen, "175"));
        SHOT("4playing");
        Press(kButton_A, 1, &Ctx); assert(QuizAnswered == 2);
        Press(kButton_Down, 2, &Ctx); Press(kButton_A, 1, &Ctx); assert(QuizAnswered == 4);
        Press(kButton_Down, 2, &Ctx); Press(kButton_A, 1, &Ctx); assert(QuizAnswered == 1);
        QuizAnswered = 0;
        Click(kButton_Start, &Ctx); Click(kButton_Select, &Ctx);                    // nothing
        Held = (1u << kButton_Start) | (1u << kButton_Select); for (int k = 0; k < 400; ++k) AudioUI_Draw(&Ctx);
        Held = 0; AudioUI_Draw(&Ctx);
        assert(!AudioUI_IsLocked() && Quiz.State == kAudioUI_QuizPlaying && Text(Screen, "The Feels"));
        const int Pauses = QuizPauses;
        Press(kButton_B, 1, &Ctx); assert(QuizPauses == Pauses + 1 && QuizStops == Stops);
        Quiz.Right = 1; Quiz.Picked = 1; Quiz.Points = 85; Quiz.Score = 260; snprintf(Quiz.Artist, sizeof(Quiz.Artist), "YOASOBI");
        SetQuiz(kAudioUI_QuizAnswer); AudioUI_Draw(&Ctx); SHOT("5right");
        assert(Text(Screen, "YOASOBI") && Text(Screen, "260"));
        const int Nexts = QuizNexts;
        Press(kButton_A, 1, &Ctx); assert(QuizNexts == Nexts + 1);
        Quiz.Picked = 0; Quiz.Points = 0; ++Quiz.Generation; AudioUI_Draw(&Ctx); SHOT("6wrong");
        assert(Text(Screen, Tr("Wrong")));
        Quiz.Picked = -1; Quiz.TimeLeft = 0; ++Quiz.Generation; AudioUI_Draw(&Ctx); SHOT("7time");
        assert(Text(Screen, Tr("Time's up")));
        snprintf(Quiz.Message, sizeof(Quiz.Message), "Headphones disconnected");
        SetQuiz(kAudioUI_QuizPaused); AudioUI_Draw(&Ctx); SHOT("8paused");
        Press(kButton_A, 1, &Ctx); assert(QuizNexts == Nexts + 2);
        // The menu closed: paused, and still there afterwards.
        Visible = false; for (int k = 0; k < 100; ++k) AudioUI_Draw(&Ctx);
        assert(QuizPauses > Pauses + 1 && QuizStops == Stops);
        Visible = true;
        Quiz.Score = Quiz.Best = 680; Quiz.Correct = 8; Quiz.NewBest = l % 2 == 0; Quiz.Best = l % 2 ? 720 : 680;
        SetQuiz(kAudioUI_QuizOver); AudioUI_Draw(&Ctx); SHOT("9over");
        assert(Text(Screen, "8/10") && !Text(Screen, "3/10"));
        const int Before = QuizStarts;
        Press(kButton_A, 1, &Ctx); assert(QuizStarts == Before + 1);
        SetQuiz(kAudioUI_QuizOver); AudioUI_Draw(&Ctx);
        Press(kButton_Down, 1, &Ctx); Press(kButton_A, 1, &Ctx);                    // Back
        assert(QuizStops == Stops + 1 && Text(Screen, Tr("Song Quiz")) && AudioUI_ClaimedButtons() == 0);
        // Leaving the tab in the middle of it
        Press(kButton_A, 1, &Ctx);
        AudioUI_OnTransition(NULL);
        assert(QuizStops == Stops + 2);
        AudioUI_Draw(&Ctx);
    }
    OSD_SetLanguage(kLang_English);
    puts("PASS: menus, song lists and Now Playing; saved devices; sound settings; Song Quiz");
    return 0;
}

uint16_t Button_GetHeld(void) { return Held; }
