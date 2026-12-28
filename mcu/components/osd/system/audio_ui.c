#include "audio_ui.h"
#include "quiz_ui.h"

#include "brightness.h"
#include "button.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "osd.h"
#include "tab_shared.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

// Layout matches the BACKUPS tab (rom_browser_ui.c).

// Labels are refreshed on every draw (the music status changes every
// second). Setting a label's text or long mode again, even to the same
// value, restarts its scrolling from the start, so long names never got to
// scroll: only change what changed.
static void SetText(lv_obj_t *pLabel, const char *pText)
{
    const char *pNow = lv_label_get_text(pLabel);
    if (pNow != NULL && pText != NULL && strcmp(pNow, pText) == 0) return;
    lv_label_set_text(pLabel, pText);
}

static void SetLongMode(lv_obj_t *pLabel, lv_label_long_mode_t Mode)
{
    if (lv_label_get_long_mode(pLabel) == Mode) return;
    lv_label_set_long_mode(pLabel, Mode);
}

// What each list row shows now. Restyling a label (font, color) also
// restarts its scrolling, so a row that hasn't changed isn't touched.
typedef struct {
    bool Valid, Selected, IsName, WithValues;
    char Name[128], Value[48];
} ShownRow_t;
static ShownRow_t ShownRows[8];

enum {
    kVisibleRows = 5,
    kRowHeight = 12,
    kListX = 18,
    kListY = 42,
    kListW = 126,
    kNameW = 90,
    kValueX = 80,
    kValueW = 64,
    kDigitW = 7,
    kHintY = 101,

    // NOW PLAYING covers the whole screen.
    kNpX = 6,
    kNpW = 148,
    kNpNameY = 16,              // title, artist, album, source: name font lines
    kNpNameStep = 12,

    // A name row (name font) is drawn this much higher than a menu row: its
    // lines have room for accents above the capitals.
    kNameRowRaise = 3,
    kNameBoxTop = 3,            // (both rows' text is at the same height)
    kNameBoxH = 13,
};

enum {
    kComboHold_ms = 3000,
    kScrollHold_ms = 400,           // UP/DOWN held this long in a list of songs: keeps going
    kScrollRepeat_ms = 90,
    kBrowseProgress_ms = 200,
    kSkimHold_ms = 450,             // LEFT/RIGHT held this long: skimming, not a tap
    kSkimRepeat_ms = 350,           // one step this often while held
    kSkimFast_ms = 2500,            // held longer: bigger steps
    kSkimStep_s = 10,
    kSkimFastStep_s = 30,       // hold SELECT + START this long to lock / unlock
    kClickMax_ms = 1000,        // longer presses of START / SELECT do nothing
    kToast_ms = 2500,
    kReopenAfter_ms = 600,      // locked: menu closed this long -> open it again
    kReopenEvery_ms = 2000,
    kReleaseAfter_ms = 3000,    // menu closed this long -> free the song lists (RAM for the game)
};

enum {
    kBit_Start = 1u << kButton_Start,
    kBit_Select = 1u << kButton_Select,
    kBit_OtherButtons = 0xFFu & ~(kBit_Start | kBit_Select),   // A, B, d-pad
};

typedef enum {
    kScreen_Root,           // the menus: Audio, and Music / Bluetooth / Sound in it
    kScreen_MusicMenu,
    kScreen_BtMenu,
    kScreen_SoundMenu,
    kNumMenus,
    kScreen_Scan = kNumMenus,
    kScreen_Devices,        // remembered Bluetooth devices
    kScreen_Library,        // folders
    kScreen_Browse,         // artists, albums, songs, genres, years
    kScreen_AddTo,          // pick a playlist for a song or folder
    kScreen_Playlists,
    kScreen_Playlist,       // one playlist's songs
    kScreen_Rename,
    kScreen_NowPlaying,     // NOW PLAYING
    kScreen_Quiz,           // SONG QUIZ (quiz_ui.c)
} Screen_t;

typedef enum {
    // Audio
    kRow_PlayPause,
    kRow_NowPlaying,
    kRow_StopMusic,
    kRow_MusicMenu,
    kRow_BtMenu,
    kRow_SoundMenu,
    // Music
    kRow_Artists,           // (these five as in AudioUIBrowse_t)
    kRow_Albums,
    kRow_Songs,
    kRow_Genres,
    kRow_Years,
    kRow_Library,
    kRow_Playlists,
    kRow_ShuffleAll,
    kRow_Shuffle,
    kRow_Repeat,
    kRow_Quiz,
    // Bluetooth
    kRow_Bluetooth,
    kRow_Headphones,
    kRow_Devices,
    kRow_PairNew,
    kRow_Aggressive,
    // Sound
    kRow_GameSound,
    kRow_MuteGame,
    kRow_SoundCheck,
    kRow_Eq,
    kRow_Mono,
    kRow_Speed,
    kRow_AutoPause,
    kNumRows,
} Row_t;

static const char *const kRowNames[kNumRows] = {
    [kRow_PlayPause]  = "Play/Pause",
    [kRow_NowPlaying] = "Now Playing",
    [kRow_StopMusic]  = "Stop Music",
    [kRow_MusicMenu]  = "Music",
    [kRow_BtMenu]     = "Bluetooth Settings",
    [kRow_SoundMenu]  = "Playback Settings",
    [kRow_Artists]    = "Artists",
    [kRow_Albums]     = "Albums",
    [kRow_Songs]      = "Songs",
    [kRow_Genres]     = "Genres",
    [kRow_Years]      = "Year",
    [kRow_Library]    = "Folders",
    [kRow_Playlists]  = "Playlists",
    [kRow_ShuffleAll] = "Shuffle All",
    [kRow_Shuffle]    = "Shuffle",
    [kRow_Repeat]     = "Repeat",
    [kRow_Quiz]       = "Song Quiz",
    [kRow_Bluetooth]  = "Bluetooth",
    [kRow_Headphones] = "Device",
    [kRow_Devices]    = "Saved Devices",
    [kRow_PairNew]    = "Pair New",
    [kRow_Aggressive] = "Aggressive",
    [kRow_GameSound]  = "Game Sound",
    [kRow_MuteGame]   = "Mute Game",
    [kRow_SoundCheck] = "Sound Check",
    [kRow_Eq]         = "Equalizer",
    [kRow_Mono]       = "Mono",
    [kRow_Speed]      = "Speed",
    [kRow_AutoPause]  = "Auto-Pause",
};

// A menu's rows are consecutive in Row_t. B in it goes back to its Parent row.
static const struct { uint8_t First, Count, Parent; } kMenus[kNumMenus] = {
    [kScreen_Root]      = {kRow_PlayPause, kRow_SoundMenu - kRow_PlayPause + 1, kRow_PlayPause},
    [kScreen_MusicMenu] = {kRow_Artists,   kRow_Quiz - kRow_Artists + 1,         kRow_MusicMenu},
    [kScreen_BtMenu]    = {kRow_Bluetooth, kRow_Aggressive - kRow_Bluetooth + 1, kRow_BtMenu},
    [kScreen_SoundMenu] = {kRow_GameSound, kRow_AutoPause - kRow_GameSound + 1,      kRow_SoundMenu},
};

// Rows above the songs in a playlist
enum { kPlRow_PlayAll, kPlRow_Rename, kPlRow_FirstSong };

// Letters for naming a playlist (UP/DOWN cycles through them, SELECT switches
// between capitals and small letters).
static const char kNameChars[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-'&!?.,()+#<>:/*\"";

typedef struct {
    AudioUIBackend_t B;
    bool HaveBackend;

    Screen_t Screen;
    Screen_t ReturnScreen;          // where B goes from NOW PLAYING
    size_t MenuSelected[kNumMenus]; // row in each menu
    size_t ScanSelected;
    size_t DevSelected;
    size_t DevConfirm;              // device waiting for a second START (SIZE_MAX: none)
    size_t LibSelected;
    size_t LibResume;               // cursor to restore when a released list is read again
    size_t LibCount;
    bool LibOpen;
    esp_err_t LibError;

    // Artists, albums, songs, genres, years
    AudioUIBrowse_t BrView;
    size_t BrSelected;
    AudioUIBrowseState_t BrState;   // as last shown
    uint32_t BrDone, BrShownAt;

    // Playlists
    bool PlLoaded;
    esp_err_t PlError;
    size_t PlCount;
    size_t PlSelected;              // row: 0 = NEW PLAYLIST, then playlists
    size_t PlConfirm;               // row waiting for a second START (SIZE_MAX: none)
    size_t PlOpen;                  // open playlist (index in the list)
    char PlName[256];               // its name (raw)
    size_t SongCount;
    size_t SongSelected;            // row: PLAY ALL, RENAME, then songs
    size_t SongConfirm;

    // Adding a song / folder from MUSIC
    bool AddLoaded;
    esp_err_t AddError;
    size_t AddSelected;             // row: 0 = NEW PLAYLIST, then playlists
    char AddPath[300];
    bool AddFolder;
    Screen_t AddReturn;             // the list it was picked from

    // Renaming
    char Name[256];                 // UTF-8: letters that can't be typed here stay as they are
    size_t NameLength;              // bytes
    size_t Cursor;                  // byte its letter starts at (NameLength: the end)
    bool SmallLetters;

    // NOW PLAYING: lock and screen off
    bool Locked;
    bool ScreenOff;
    uint16_t PrevHeld;
    uint32_t StartDownAt, SelectDownAt;
    bool StartSpoiled, SelectSpoiled;
    uint32_t ComboSince;            // 0: not holding SELECT + START
    bool ComboFired;
    int ComboShown;
    uint32_t HiddenSince;           // menu closed since (0: open)
    uint32_t LastReopen;
    bool ListsReleased;             // song lists freed while the menu is closed

    char Toast[160];
    uint32_t ToastUntil;            // 0: none

    bool GameStopped;               // last value given to SetGameStopped

    // NOW PLAYING: LEFT/RIGHT tapped = previous/next song, held = skim
    int SkimDir;                    // -1 / +1 while LEFT / RIGHT is down, 0: not
    uint32_t SkimDownAt, SkimNextAt;
    bool Skimmed;                   // this press skimmed (so it's no tap)

    // Lists of songs: UP/DOWN held keeps going
    int ScrollDir;
    uint32_t ScrollNextAt;

    lv_obj_t *pNames[kVisibleRows];
    lv_obj_t *pValues[kVisibleRows];
    lv_obj_t *pSelection;
    lv_obj_t *pStatus;
    lv_obj_t *pHint;
    bool RowIsName;                 // set by a GetRow function: the row is a name (Unicode font)
    bool RowHasCount;               // and so is this: a name with a number on the right

    // NOW PLAYING
    lv_obj_t *pNpBg;
    lv_obj_t *pNpHeader;
    lv_obj_t *pNpBadge;
    lv_obj_t *pNpTitle;
    lv_obj_t *pNpArtist;
    lv_obj_t *pNpAlbum;
    lv_obj_t *pNpSource;
    lv_obj_t *pNpState;
    lv_obj_t *pNpInfo;
    lv_obj_t *pNpLegend;
    lv_obj_t *pBlackout;            // screen off

    bool RenderValid;
    uint32_t SeenBtGen;
    uint32_t SeenMusicGen;
} AudioUIContext_t;

static AudioUIContext_t Ctx = {
    .LibResume = SIZE_MAX,
    .DevConfirm = SIZE_MAX,
    .PlConfirm = SIZE_MAX,
    .SongConfirm = SIZE_MAX,
};

void AudioUI_RegisterBackend(const AudioUIBackend_t *pBackend)
{
    if (pBackend == NULL) return;
    Ctx.B = *pBackend;
    Ctx.HaveBackend = true;
}

// ---------------------------------------------------------------------------
// Text helpers
// ---------------------------------------------------------------------------

// Text from elsewhere (names, messages), as the fonts can show it.
static void Sanitize(const char *pIn, char *pOut, size_t OutSize)
{
    OSD_NameText(pIn, pOut, OutSize, false);
}

// A file or folder name for a list: no folders in front, no extension.
static void SanitizeTitle(const char *pName, bool Directory, char *pOut, size_t OutSize)
{
    char Temp[128];
    const char *pSlash = pName != NULL ? strrchr(pName, '/') : NULL;
    snprintf(Temp, sizeof(Temp), "%.127s", pSlash != NULL ? pSlash + 1 : (pName != NULL ? pName : ""));
    if (!Directory)
    {
        char *pDot = strrchr(Temp, '.');
        if (pDot != NULL) *pDot = '\0';
    }
    char Clean[60];                     // callers' buffers hold 64
    Sanitize(Temp, Clean, sizeof(Clean));
    if (Directory) snprintf(pOut, OutSize, "[%s]", Clean);
    else snprintf(pOut, OutSize, "%s", Clean);
}

// A song, folder or game name for a list, in the name font: the tag title if
// there is one, else the file name without folders or extension. Marks the
// row as a name (see ShowList).
static void NameTitle(const char *pName, const char *pTitle, bool Directory, char *pOut, size_t OutSize)
{
    Ctx.RowIsName = true;
    if (pTitle != NULL && pTitle[0] != '\0')
    {
        // A song's title, or an album folder's album name.
        char Clean[128];
        OSD_NameText(pTitle, Clean, sizeof(Clean), false);
        if (Directory) snprintf(pOut, OutSize, "[%s]", Clean);
        else snprintf(pOut, OutSize, "%s", Clean);
        return;
    }
    char Temp[160];
    const char *pSlash = pName != NULL ? strrchr(pName, '/') : NULL;
    snprintf(Temp, sizeof(Temp), "%s", pSlash != NULL ? pSlash + 1 : (pName != NULL ? pName : ""));
    if (!Directory)
    {
        char *pDot = strrchr(Temp, '.');
        if (pDot != NULL) *pDot = '\0';
    }
    char Clean[128];
    OSD_NameText(Temp, Clean, sizeof(Clean), true);
    if (Directory) snprintf(pOut, OutSize, "[%s]", Clean);
    else snprintf(pOut, OutSize, "%s", Clean);
}

// Real milliseconds (the FreeRTOS clock; LVGL's ran 1000 times too fast
// before 0.2, and this doesn't depend on it).
static uint32_t Now_ms(void)
{
    const uint32_t t = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
    return t != 0 ? t : 1;      // 0 means "not set" in the context
}

static void Toast(const char *pText)
{
    Sanitize(Tr(pText), Ctx.Toast, sizeof(Ctx.Toast));
    Ctx.ToastUntil = Now_ms() + kToast_ms;
    if (Ctx.ToastUntil == 0) Ctx.ToastUntil = 1;
    Ctx.RenderValid = false;
}

static int ComboSecondsLeft(void)
{
    const uint32_t Held = Now_ms() - Ctx.ComboSince;
    return Held >= kComboHold_ms ? 0 : (int)((kComboHold_ms - Held + 999) / 1000);
}

// ---------------------------------------------------------------------------
// Objects
// ---------------------------------------------------------------------------
static lv_obj_t *Label(lv_obj_t *pScreen, int X, int Y, int Width)
{
    lv_obj_t *pLabel = lv_label_create(pScreen);
    lv_obj_add_style(pLabel, OSD_GetStyleTextWhite(), 0);
    OSD_SetScrollStyle(pLabel);         // wait, scroll gently, pause, repeat
    lv_obj_set_pos(pLabel, X, Y);
    lv_obj_set_width(pLabel, Width);
    return pLabel;
}

static lv_obj_t *BlackBox(lv_obj_t *pScreen)
{
    lv_obj_t *pBox = lv_obj_create(pScreen);
    lv_obj_remove_style_all(pBox);
    lv_obj_set_pos(pBox, 0, 0);
    lv_obj_set_size(pBox, kOSD_Width_px, kOSD_Height_px);
    lv_obj_set_style_bg_color(pBox, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(pBox, LV_OPA_COVER, 0);
    lv_obj_clear_flag(pBox, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(pBox, LV_OBJ_FLAG_HIDDEN);
    return pBox;
}

static void CreateObjects(lv_obj_t *pScreen, lv_color_t Accent)
{
    Ctx.pStatus = Label(pScreen, kListX, kListY, kListW);
    SetLongMode(Ctx.pStatus, LV_LABEL_LONG_WRAP);

    Ctx.pHint = Label(pScreen, kListX + 2, kHintY, kListW);     // (right of the corner stripes)
    SetLongMode(Ctx.pHint, LV_LABEL_LONG_SCROLL_CIRCULAR);

    Ctx.pSelection = lv_obj_create(pScreen);
    lv_obj_remove_style_all(Ctx.pSelection);
    lv_obj_set_size(Ctx.pSelection, kListW + 4, kNameBoxH);
    lv_obj_set_style_border_color(Ctx.pSelection, Accent, 0);
    lv_obj_set_style_border_width(Ctx.pSelection, 1, 0);

    for (size_t Row = 0; Row < kVisibleRows; ++Row)
    {
        Ctx.pNames[Row] = Label(pScreen, kListX, kListY + Row * kRowHeight, kListW);
        lv_obj_set_height(Ctx.pNames[Row], kRowHeight - 2);
        SetLongMode(Ctx.pNames[Row], LV_LABEL_LONG_DOT);

        Ctx.pValues[Row] = Label(pScreen, kValueX, kListY + Row * kRowHeight, kValueW);
        lv_obj_set_height(Ctx.pValues[Row], kRowHeight - 2);
        SetLongMode(Ctx.pValues[Row], LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(Ctx.pValues[Row], LV_TEXT_ALIGN_RIGHT, 0);
    }

    // NOW PLAYING, on top of the menu (created after it, so drawn over it).
    Ctx.pNpBg = BlackBox(pScreen);
    Ctx.pNpHeader = Label(pScreen, kNpX, 6, 84);
    lv_obj_set_style_text_color(Ctx.pNpHeader, Accent, 0);
    Ctx.pNpBadge = Label(pScreen, kNpX + 84, 6, kNpW - 84);
    lv_obj_set_style_text_align(Ctx.pNpBadge, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_color(Ctx.pNpBadge, Accent, 0);
    // Title, artist, album and where it's playing from, in the name font.
    lv_obj_t **NameLines[] = {&Ctx.pNpTitle, &Ctx.pNpArtist, &Ctx.pNpAlbum, &Ctx.pNpSource};
    for (size_t k = 0; k < ARRAY_SIZE(NameLines); ++k)
    {
        lv_obj_t *pLine = Label(pScreen, kNpX, kNpNameY + (int)k * kNpNameStep, kNpW);
        lv_obj_set_style_text_font(pLine, OSD_GetNameFont(), 0);
        lv_obj_set_height(pLine, kNpNameStep);
        SetLongMode(pLine, LV_LABEL_LONG_SCROLL_CIRCULAR);     // title, artist, album, source: all scroll when too long
        lv_obj_set_style_text_color(pLine, lv_color_hex(k == 0 ? 0xffffff : k == 1 ? 0xcccccc : 0x999999), 0);
        *NameLines[k] = pLine;
    }
    Ctx.pNpState = Label(pScreen, kNpX, 68, kNpW);
    SetLongMode(Ctx.pNpState, LV_LABEL_LONG_DOT);
    Ctx.pNpInfo = Label(pScreen, kNpX, 78, kNpW);
    SetLongMode(Ctx.pNpInfo, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_color(Ctx.pNpInfo, lv_color_hex(0x999999), 0);
    Ctx.pNpLegend = Label(pScreen, kNpX, 91, kNpW);
    SetLongMode(Ctx.pNpLegend, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_color(Ctx.pNpLegend, lv_color_hex(0x999999), 0);
    lv_obj_t *NowPlaying[] = {Ctx.pNpHeader, Ctx.pNpBadge, Ctx.pNpTitle, Ctx.pNpArtist, Ctx.pNpAlbum,
                              Ctx.pNpSource, Ctx.pNpState, Ctx.pNpInfo, Ctx.pNpLegend};
    for (size_t k = 0; k < ARRAY_SIZE(NowPlaying); ++k) lv_obj_add_flag(NowPlaying[k], LV_OBJ_FLAG_HIDDEN);

    Ctx.pBlackout = BlackBox(pScreen);
}

static void DeleteObjects(void)
{
    lv_obj_t **Singles[] = {&Ctx.pStatus, &Ctx.pHint, &Ctx.pSelection,
                            &Ctx.pNpBg, &Ctx.pNpHeader, &Ctx.pNpBadge, &Ctx.pNpTitle, &Ctx.pNpArtist,
                            &Ctx.pNpAlbum, &Ctx.pNpSource, &Ctx.pNpState, &Ctx.pNpInfo, &Ctx.pNpLegend,
                            &Ctx.pBlackout};
    for (size_t k = 0; k < ARRAY_SIZE(Singles); ++k)
    {
        if (*Singles[k] != NULL) lv_obj_del(*Singles[k]);
        *Singles[k] = NULL;
    }
    for (size_t Row = 0; Row < kVisibleRows; ++Row)
    {
        if (Ctx.pNames[Row] != NULL) lv_obj_del(Ctx.pNames[Row]);
        if (Ctx.pValues[Row] != NULL) lv_obj_del(Ctx.pValues[Row]);
        Ctx.pNames[Row] = Ctx.pValues[Row] = NULL;
        ShownRows[Row].Valid = false;
    }
}

static void ShowNowPlayingObjects(bool Show)
{
    lv_obj_t *Objects[] = {Ctx.pNpBg, Ctx.pNpHeader, Ctx.pNpBadge, Ctx.pNpTitle, Ctx.pNpArtist,
                           Ctx.pNpAlbum, Ctx.pNpSource, Ctx.pNpState, Ctx.pNpInfo, Ctx.pNpLegend};
    for (size_t k = 0; k < ARRAY_SIZE(Objects); ++k)
    {
        if (Show) lv_obj_clear_flag(Objects[k], LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(Objects[k], LV_OBJ_FLAG_HIDDEN);
    }
    if (Show)
    {
        // Other menu pieces may have been created since; stay on top of them.
        for (size_t k = 0; k < ARRAY_SIZE(Objects); ++k) lv_obj_move_foreground(Objects[k]);
    }
}

// Shows a scrolling list. pGetRow fills the name/value for an index.
typedef void (*GetRowFn_t)(size_t Index, char *pName, size_t NameSize, char *pValue, size_t ValueSize,
                           const AudioUIBtStatus_t *pBt, const AudioUIMusicStatus_t *pMusic);

static void ShowList(size_t Count, size_t Selected, bool WithValues, GetRowFn_t GetRow,
                     const AudioUIBtStatus_t *pBt, const AudioUIMusicStatus_t *pMusic)
{
    lv_obj_add_flag(Ctx.pStatus, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(Ctx.pSelection, LV_OBJ_FLAG_HIDDEN);
    const size_t First = Selected < kVisibleRows ? 0 : Selected - kVisibleRows + 1;
    for (size_t Row = 0; Row < kVisibleRows; ++Row)
    {
        const size_t Index = First + Row;
        if (Index >= Count)
        {
            lv_obj_add_flag(Ctx.pNames[Row], LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(Ctx.pValues[Row], LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        char Name[128] = "", Value[48] = "";
        Ctx.RowIsName = Ctx.RowHasCount = false;
        GetRow(Index, Name, sizeof(Name), Value, sizeof(Value), pBt, pMusic);
        const bool HasCount = Ctx.RowHasCount;      // the name gets the room the number leaves
        const bool IsName = HasCount || ((Ctx.RowIsName || Lang_Get() != kLang_English) && !WithValues);   // (accents, kanji)
        const bool IsSelected = Index == Selected;
        const lv_color_t Color = lv_color_hex(IsSelected ? 0xffffff : 0x999999);
        const int RowY = kListY + (int)Row * kRowHeight;
        if (IsSelected)
        {
            lv_obj_set_pos(Ctx.pSelection, kListX - 3, RowY - kNameBoxTop);
        }
        ShownRow_t *pShown = &ShownRows[Row];
        if (pShown->Valid && pShown->Selected == IsSelected && pShown->IsName == IsName &&
            pShown->WithValues == WithValues && strcmp(pShown->Name, Name) == 0 &&
            strcmp(pShown->Value, Value) == 0 && !lv_obj_has_flag(Ctx.pNames[Row], LV_OBJ_FLAG_HIDDEN))
            continue;       // unchanged: leave it alone (and scrolling)
        *pShown = (ShownRow_t){.Valid = true, .Selected = IsSelected, .IsName = IsName, .WithValues = WithValues};
        snprintf(pShown->Name, sizeof(pShown->Name), "%s", Name);
        snprintf(pShown->Value, sizeof(pShown->Value), "%s", Value);

        lv_obj_clear_flag(Ctx.pNames[Row], LV_OBJ_FLAG_HIDDEN);
        if (IsName)
        {
            lv_obj_set_style_text_font(Ctx.pNames[Row], OSD_GetNameFont(), 0);
            lv_obj_set_pos(Ctx.pNames[Row], kListX, RowY - kNameRowRaise);
            lv_obj_set_height(Ctx.pNames[Row], kRowHeight);
        }
        else
        {
            lv_obj_remove_local_style_prop(Ctx.pNames[Row], LV_STYLE_TEXT_FONT, 0);
            lv_obj_set_pos(Ctx.pNames[Row], kListX, RowY);
            lv_obj_set_height(Ctx.pNames[Row], kRowHeight - 2);
        }
        lv_obj_set_width(Ctx.pNames[Row], HasCount ? kListW - 4 - kDigitW * (int)strlen(Value) : WithValues ? kNameW : kListW);
        SetLongMode(Ctx.pNames[Row],
            (IsSelected && (HasCount || !WithValues)) ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_color(Ctx.pNames[Row], Color, 0);
        SetText(Ctx.pNames[Row], Name);

        if (WithValues)
        {
            lv_obj_clear_flag(Ctx.pValues[Row], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_text_color(Ctx.pValues[Row], Color, 0);
            lv_obj_set_x(Ctx.pValues[Row], HasCount ? kValueX - 2 : kValueX);
            SetText(Ctx.pValues[Row], Value);
        }
        else
        {
            lv_obj_add_flag(Ctx.pValues[Row], LV_OBJ_FLAG_HIDDEN);
        }

    }
}

static void ShowMessage(const char *pText)
{
    for (size_t Row = 0; Row < kVisibleRows; ++Row)
    {
        lv_obj_add_flag(Ctx.pNames[Row], LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(Ctx.pValues[Row], LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_add_flag(Ctx.pSelection, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(Ctx.pStatus, LV_OBJ_FLAG_HIDDEN);
    SetText(Ctx.pStatus, Tr(pText));
}

// The hint line; a recent toast or the lock countdown takes its place.
// The hint line in the menu font (the normal case) or, for a song title, in
// the name font (3 px higher, it is taller).
static void HintFont(bool Name)
{
    if (Lang_Get() != kLang_English) Name = true;       // room for accents and kanji
    if (Name) lv_obj_set_style_text_font(Ctx.pHint, OSD_GetNameFont(), 0);
    else lv_obj_remove_local_style_prop(Ctx.pHint, LV_STYLE_TEXT_FONT, 0);
    lv_obj_set_y(Ctx.pHint, Name ? kHintY - 3 : kHintY);
}

// Longer hints are put together here (other languages need more bytes; not on
// the display task's small stack). Only used while drawing.
static char HintText[240];

static const char *HoldText(void)
{
    return Ctx.Locked ? Tr("Keep holding: unlock in %d") : Tr("Keep holding: lock in %d");
}

static void SetHint(const char *pText)
{
    static char Clean[240];
    int Code;
    pText = Tr(pText);
    // The one message from the Bluetooth part with a number in it.
    if (Lang_Get() != kLang_English && sscanf(pText, "Pairing failed (%d)", &Code) == 1)
    {
        snprintf(HintText, sizeof(HintText), Tr("Pairing failed (%d)"), Code);
        pText = HintText;
    }
    HintFont(false);
    if (Ctx.ComboSince != 0)
    {
        snprintf(Clean, sizeof(Clean), HoldText(), ComboSecondsLeft());
    }
    else if (Ctx.ToastUntil != 0)
    {
        snprintf(Clean, sizeof(Clean), "%s", Ctx.Toast);
    }
    else
    {
        Sanitize(pText, Clean, sizeof(Clean));
    }
    SetText(Ctx.pHint, Clean);
}

// Errors from the SD card, for messages.
static const char *SdErrorText(esp_err_t Error)
{
    return Error == ESP_ERR_NOT_FOUND ? Tr("No SD card installed") :
           Error == ESP_ERR_TIMEOUT ? Tr("SD card not responding") :
           Error == ESP_ERR_NO_MEM ? Tr("Not enough memory") :
           Tr("Could not read SD card");
}

static void SetScreenOff(bool Off)
{
    if (Ctx.ScreenOff == Off) return;
    Ctx.ScreenOff = Off;
    Brightness_SetScreenOff(Off);
    Ctx.RenderValid = false;
}

static void GoNowPlaying(Screen_t From)
{
    Ctx.ReturnScreen = From == kScreen_NowPlaying ? kScreen_Root : From;
    Ctx.Screen = kScreen_NowPlaying;
}

void AudioUI_OpenMusicMode(void)
{
    GoNowPlaying(kScreen_Root);
    Ctx.RenderValid = false;
}

bool AudioUI_IsLocked(void)
{
    return Ctx.Locked;
}

// ---------------------------------------------------------------------------
// The menus
// ---------------------------------------------------------------------------
static Row_t SelectedRow(void)
{
    return (Row_t)(kMenus[Ctx.Screen].First + Ctx.MenuSelected[Ctx.Screen]);
}

// Shows the menu a row is in, with the cursor on it.
static void GoToRow(Row_t Row)
{
    for (size_t Menu = 0; Menu < kNumMenus; ++Menu)
    {
        if (Row < kMenus[Menu].First || Row >= kMenus[Menu].First + kMenus[Menu].Count) continue;
        Ctx.Screen = (Screen_t)Menu;
        Ctx.MenuSelected[Menu] = Row - kMenus[Menu].First;
    }
}

static void OpenMenu(Screen_t Menu)
{
    Ctx.Screen = Menu;
    Ctx.MenuSelected[Menu] = 0;
}

static const char *BtPowerText(const AudioUIBtStatus_t *pBt)
{
    switch (pBt->Power)
    {
        case kAudioUI_BtOff:      return "Off";
        case kAudioUI_BtStarting: return "Turning on";
        case kAudioUI_BtOn:       return "On";
        case kAudioUI_BtStopping: return "Turning off";
    }
    return "";
}

static const char *HeadphonesText(const AudioUIBtStatus_t *pBt)
{
    if (pBt->Power != kAudioUI_BtOn) return pBt->HasSaved ? "Saved" : "None";
    switch (pBt->Link)
    {
        case kAudioUI_LinkConnected:  return "Connected";
        case kAudioUI_LinkConnecting: return "Connecting";
        case kAudioUI_LinkScanning:   return "Searching";
        case kAudioUI_LinkIdle:       return pBt->HasSaved ? "Waiting" : "None";
    }
    return "";
}

static bool ShuffleOn(void)
{
    return Ctx.B.GetShuffle != NULL && Ctx.B.GetShuffle();
}

static const char *const kRepeatNames[] = {"Off", "All", "One"};

static int RepeatMode(void)
{
    const int Mode = Ctx.B.GetRepeat != NULL ? Ctx.B.GetRepeat() : 0;
    return Mode > 0 && Mode < (int)ARRAY_SIZE(kRepeatNames) ? Mode : 0;
}

static void NextRepeat(void)
{
    if (Ctx.B.SetRepeat != NULL) Ctx.B.SetRepeat((RepeatMode() + 1) % (int)ARRAY_SIZE(kRepeatNames));
}

// START in NOW PLAYING: the order of what's playing (nothing: the setting).
static void ToggleShuffle(void)
{
    if (Ctx.B.SetShuffle == NULL || Ctx.B.SetQueueShuffle == NULL) return;
    AudioUIMusicStatus_t Music;
    Ctx.B.GetMusicStatus(&Music);
    const bool Stopped = Music.State == kAudioUI_MusicStopped;
    const bool On = Stopped ? !ShuffleOn() : !Music.Shuffle;
    if (Stopped) Ctx.B.SetShuffle(On);
    else Ctx.B.SetQueueShuffle(On);
    Toast(On ? "Shuffle on" : "Shuffle off");
}

// 1.025x
static void SpeedText(char *pText, size_t Size)
{
    const unsigned s = Ctx.B.GetSpeed != NULL ? Ctx.B.GetSpeed() : 1000;
    snprintf(pText, Size, "%u.%03ux", s / 1000, s % 1000);
}

static void GetMenuRow(size_t Index, char *pName, size_t NameSize, char *pValue, size_t ValueSize,
                       const AudioUIBtStatus_t *pBt, const AudioUIMusicStatus_t *pMusic)
{
    const Row_t Row = (Row_t)(kMenus[Ctx.Screen].First + Index);
    const AudioUIBackend_t *pB = &Ctx.B;
    const char *pText = "";
    char Speed[12];
    snprintf(pName, NameSize, "%s", Tr(kRowNames[Row]));
    switch (Row)
    {
        case kRow_PlayPause:
            pText = pMusic->State == kAudioUI_MusicPlaying ? "Playing" :
                    pMusic->State == kAudioUI_MusicPaused ? "Paused" : "Stopped";
            break;
        case kRow_MusicMenu:
            pText = ">";
            break;
        case kRow_BtMenu:
            // (Only On/Off fits; the hint line tells what's connected.)
            snprintf(pValue, ValueSize, "%s >", pBt->Power == kAudioUI_BtOn ? Tr("On") :
                     pBt->Power == kAudioUI_BtOff ? Tr("Off") : "...");
            return;
        case kRow_SoundMenu:
            // A speed that isn't normal is worth seeing here.
            if (pB->GetSpeed != NULL && pB->GetSpeed() != 1000)
            {
                SpeedText(Speed, sizeof(Speed));
                snprintf(pValue, ValueSize, "%s >", Speed);
                return;
            }
            pText = ">";
            break;
        case kRow_Shuffle:
            pText = ShuffleOn() ? "On" : "Off";
            break;
        case kRow_Repeat:
            pText = kRepeatNames[RepeatMode()];
            break;
        case kRow_Bluetooth:
            pText = BtPowerText(pBt);
            break;
        case kRow_Headphones:
            pText = HeadphonesText(pBt);
            break;
        case kRow_Devices:
            if (pBt->NumSaved > 0) snprintf(pValue, ValueSize, "%u", (unsigned)pBt->NumSaved);
            return;
        case kRow_Aggressive:
            pText = pB->GetAggressive != NULL && pB->GetAggressive() ? "On" : "Off";
            break;
        case kRow_GameSound:
            pText = pB->IsSpeakerLinkAvailable != NULL && pB->IsSpeakerLinkAvailable() &&
                    pB->GetGameToHeadphones != NULL && pB->GetGameToHeadphones() ? "Headphones" : "Speaker";
            break;
        case kRow_MuteGame:
            pText = pB->GetMuteGame != NULL && pB->GetMuteGame() ? "On" : "Off";
            break;
        case kRow_SoundCheck:
            if (pB->GetSoundCheck != NULL) pText = pB->SoundCheckName(pB->GetSoundCheck());
            break;
        case kRow_Eq:
            if (pB->GetEq != NULL) pText = pB->EqName(pB->GetEq());
            break;
        case kRow_Mono:
            pText = pB->GetMono != NULL && pB->GetMono() ? "On" : "Off";
            break;
        case kRow_Speed:
            SpeedText(Speed, sizeof(Speed));
            pText = Speed;
            break;
        case kRow_AutoPause:
            pText = pB->GetAutoPause != NULL && pB->GetAutoPause() ? "On" : "Off";
            break;
        default:
            break;
    }
    snprintf(pValue, ValueSize, "%s", pText != NULL ? Tr(pText) : "?");
}

static void MenuHint(const AudioUIBtStatus_t *pBt, const AudioUIMusicStatus_t *pMusic)
{
    const char *pHint = NULL;
    char Clean[64];
    switch (SelectedRow())
    {
        case kRow_NowPlaying:
            // (the playing song, if there is one)
            if (pMusic->State == kAudioUI_MusicStopped) pHint = "Full-screen player with screen off and lock";
            break;
        case kRow_StopMusic:   pHint = "Ends the music: game sound back to normal"; break;
        case kRow_SoundMenu:   pHint = "Game sound, sound check, equalizer, speed, auto-pause"; break;
        case kRow_BtMenu:
            if (pBt->Power != kAudioUI_BtOn || pBt->Link != kAudioUI_LinkConnected) break;
            Sanitize(pBt->SavedName, Clean, sizeof(Clean));
            snprintf(HintText, sizeof(HintText), Tr("Connected: %s"), Clean);
            pHint = HintText;
            break;
        case kRow_Library:     pHint = "Browse folders. SELECT there: Shuffle a folder"; break;
        case kRow_Playlists:   pHint = "Make and play playlists"; break;
        case kRow_ShuffleAll:  pHint = "Every song in every folder, in random order"; break;
        case kRow_Shuffle:     pHint = "On: folders and playlists you play go in random order"; break;
        case kRow_Repeat:      pHint = "All: the album, playlist, folder or group again. One: the same song"; break;
        case kRow_Quiz:        pHint = "Guess the song: 10 songs, 10 seconds each. Stops the music"; break;
        case kRow_Headphones:
            if (pBt->Power != kAudioUI_BtOn || !pBt->HasSaved) break;
            if (pBt->Link == kAudioUI_LinkIdle) pHint = "A: Connect now (takes them from other devices)";
            if (pBt->Link == kAudioUI_LinkConnected) pHint = "A: Disconnect";
            break;
        case kRow_Devices:     pHint = "Headphones, speakers, car: switch or forget"; break;
        case kRow_PairNew:     pHint = "Add headphones, a speaker or a car stereo"; break;
        case kRow_Aggressive:
            if (Ctx.B.GetAggressive == NULL) break;
            pHint = Ctx.B.GetAggressive() ? "On: Bluetooth on = take headphones from other devices"
                                          : "Off: reconnect only if Chromatic was last used";
            break;
        case kRow_GameSound:
            pHint = Ctx.B.IsSpeakerLinkAvailable == NULL || !Ctx.B.IsSpeakerLinkAvailable()
                ? "Needs the audio FPGA update (18.39)" : "Where game sound goes while headphones are connected";
            break;
        case kRow_MuteGame:    pHint = "On: no game sound while music plays. It comes back when you pause"; break;
        case kRow_SoundCheck:  pHint = "Songs (and game sound on Bluetooth) at one loudness. Left/Right: Change"; break;
        case kRow_Eq:          pHint = "Left/Right: Off, Bass, Treble, Vocal, Bass+Treble"; break;
        case kRow_Mono:        pHint = "The same sound in both ears. A: On/Off"; break;
        case kRow_Speed:       pHint = "Tape style: faster sounds higher. Left/Right: Change  A: Normal"; break;
        case kRow_AutoPause:   pHint = "On: music pauses when headphones are unplugged or Bluetooth disconnects"; break;
        default: break;
    }
    if (pHint != NULL)
    {
        SetHint(pHint);
        return;
    }
    if (pMusic->State != kAudioUI_MusicStopped)
    {
        if (pMusic->State == kAudioUI_MusicPaused && pMusic->Message[0] != '\0')
        {
            SetHint(pMusic->Message);
            return;
        }
        if (Ctx.ComboSince != 0 || Ctx.ToastUntil != 0)
        {
            SetHint("");        // shows the countdown or the toast
            return;
        }
        char Title[96];
        OSD_NameText(pMusic->Title, Title, sizeof(Title), false);
        char Line[128];
        snprintf(Line, sizeof(Line), "%s %lu:%02lu  %s", pMusic->State == kAudioUI_MusicPlaying ? "▶" : "‖",
                 (unsigned long)(pMusic->Elapsed_s / 60), (unsigned long)(pMusic->Elapsed_s % 60), Title);
        HintFont(true);
        SetText(Ctx.pHint, Line);
        return;
    }
    if (pMusic->Message[0] != '\0') { SetHint(pMusic->Message); return; }
    if (pBt->Message[0] != '\0') { SetHint(pBt->Message); return; }
    if (pBt->HasSaved) { SetHint(pBt->SavedName); return; }
    SetHint("");
}

static void DrawMenu(const AudioUIBtStatus_t *pBt, const AudioUIMusicStatus_t *pMusic)
{
    ShowList(kMenus[Ctx.Screen].Count, Ctx.MenuSelected[Ctx.Screen], true, GetMenuRow, pBt, pMusic);
    MenuHint(pBt, pMusic);
}

static void OpenLibraryScreen(void)
{
    Ctx.Screen = kScreen_Library;
    Ctx.LibOpen = false;
}

static void OpenBrowseScreen(AudioUIBrowse_t View)
{
    if (Ctx.B.BrowseOpen == NULL) return;
    Ctx.B.BrowseOpen(View);
    Ctx.BrView = View;
    Ctx.BrSelected = 0;
    Ctx.Screen = kScreen_Browse;
}

static void OpenPlaylistsScreen(void)
{
    Ctx.Screen = kScreen_Playlists;
    Ctx.PlLoaded = false;
    Ctx.PlConfirm = SIZE_MAX;
}

// pDir: a folder's full path; NULL: all music.
static void ShuffleFolder(const char *pDir)
{
    if (Ctx.B.ShuffleFolder == NULL) return;
    size_t Songs = 0;
    const esp_err_t Result = Ctx.B.ShuffleFolder(pDir, &Songs);     // reads every folder: a moment
    char Text[128];
    if (Result == ESP_OK)
    {
        GoNowPlaying(Ctx.Screen);
        snprintf(Text, sizeof(Text), Songs == 1 ? Tr("Shuffling %u song") : Tr("Shuffling %u songs"), (unsigned)Songs);
        Toast(Text);
        return;
    }
    AudioUIMusicStatus_t Music;
    Ctx.B.GetMusicStatus(&Music);
    if (Result == ESP_ERR_NOT_FOUND) Toast(pDir == NULL ? "No songs in the music folder" : "No songs in this folder");
    else if (Music.Message[0] != '\0') Toast(Music.Message);
    else Toast(SdErrorText(Result));
}

// The next of a list of named settings (LEFT: the one before).
static int NextOf(const char *(*pNameOf)(int), int Now, bool Left)
{
    int Count = 0;
    while (pNameOf(Count) != NULL) ++Count;
    return Count == 0 ? Now : Left ? (Now + Count - 1) % Count : (Now + 1) % Count;
}

static void MenuButton(Button_t Button, const AudioUIBtStatus_t *pBt, const AudioUIMusicStatus_t *pMusic)
{
    const size_t Count = kMenus[Ctx.Screen].Count;
    size_t *pSelected = &Ctx.MenuSelected[Ctx.Screen];
    if (Button == kButton_Up || Button == kButton_Down)
    {
        *pSelected = Button == kButton_Up ? (*pSelected == 0 ? Count - 1 : *pSelected - 1) : (*pSelected + 1) % Count;
        return;
    }
    if (Button == kButton_B)
    {
        if (Ctx.Screen != kScreen_Root) GoToRow((Row_t)kMenus[Ctx.Screen].Parent);
        return;
    }
    // LEFT/RIGHT change the settings in Sound (elsewhere they change tabs).
    const bool Left = Button == kButton_Left, Right = Button == kButton_Right;
    if (Button != kButton_A && !(Ctx.Screen == kScreen_SoundMenu && (Left || Right))) return;

    const bool On = pBt->Power == kAudioUI_BtOn;
    switch (SelectedRow())
    {
        case kRow_Bluetooth:
            if (pBt->Power == kAudioUI_BtOff) Ctx.B.SetBtEnabled(true);
            else if (On) Ctx.B.SetBtEnabled(false);
            break;

        case kRow_Headphones:
            if (pBt->Power == kAudioUI_BtOff)
            {
                // Turning on reconnects to saved headphones automatically.
                Ctx.B.SetBtEnabled(true);
                if (!pBt->HasSaved)
                {
                    Ctx.B.StartScan();
                    Ctx.Screen = kScreen_Scan;
                    Ctx.ScanSelected = 0;
                }
            }
            else if (!On) break;
            else if (pBt->Link == kAudioUI_LinkConnected) Ctx.B.Disconnect();
            else if (pBt->Link == kAudioUI_LinkIdle && pBt->HasSaved) Ctx.B.ConnectSaved();
            else if (!pBt->HasSaved)
            {
                Ctx.B.StartScan();
                Ctx.Screen = kScreen_Scan;
                Ctx.ScanSelected = 0;
            }
            break;

        case kRow_PairNew:
            if (pBt->Power == kAudioUI_BtOff) Ctx.B.SetBtEnabled(true);
            Ctx.B.StartScan();      // queued behind the enable request
            Ctx.Screen = kScreen_Scan;
            Ctx.ScanSelected = 0;
            break;

        case kRow_Devices:
            Ctx.Screen = kScreen_Devices;
            Ctx.DevSelected = 0;
            Ctx.DevConfirm = SIZE_MAX;
            break;

        case kRow_MusicMenu:
            OpenMenu(kScreen_MusicMenu);
            break;

        case kRow_BtMenu:
            OpenMenu(kScreen_BtMenu);
            break;

        case kRow_SoundMenu:
            OpenMenu(kScreen_SoundMenu);
            break;

        case kRow_Artists:
        case kRow_Albums:
        case kRow_Songs:
        case kRow_Genres:
        case kRow_Years:
            OpenBrowseScreen((AudioUIBrowse_t)(SelectedRow() - kRow_Artists));
            break;

        case kRow_Library:
            OpenLibraryScreen();
            break;

        case kRow_ShuffleAll:
            ShuffleFolder(NULL);
            break;

        case kRow_Playlists:
            OpenPlaylistsScreen();
            break;

        case kRow_Quiz:
            if (Ctx.B.QuizStart == NULL) break;
            Ctx.B.QuizStart();
            Ctx.Screen = kScreen_Quiz;
            break;

        case kRow_NowPlaying:
            GoNowPlaying(kScreen_Root);
            break;

        case kRow_PlayPause:
            if (pMusic->State == kAudioUI_MusicStopped) OpenLibraryScreen();
            else Ctx.B.TogglePause();
            break;

        case kRow_StopMusic:
            if (pMusic->State != kAudioUI_MusicStopped)
            {
                Ctx.B.Stop();
                Toast("Music stopped");
            }
            break;

        case kRow_Shuffle:
            if (Ctx.B.SetShuffle != NULL) Ctx.B.SetShuffle(!ShuffleOn());
            break;

        case kRow_Repeat:
            NextRepeat();
            break;

        case kRow_GameSound:
            if (Ctx.B.IsSpeakerLinkAvailable != NULL && Ctx.B.IsSpeakerLinkAvailable() &&
                Ctx.B.GetGameToHeadphones != NULL && Ctx.B.SetGameToHeadphones != NULL)
                Ctx.B.SetGameToHeadphones(!Ctx.B.GetGameToHeadphones());
            break;

        case kRow_MuteGame:
            if (Ctx.B.GetMuteGame != NULL && Ctx.B.SetMuteGame != NULL)
                Ctx.B.SetMuteGame(!Ctx.B.GetMuteGame());
            break;

        case kRow_Aggressive:
            if (Ctx.B.GetAggressive != NULL && Ctx.B.SetAggressive != NULL)
                Ctx.B.SetAggressive(!Ctx.B.GetAggressive());
            break;

        case kRow_SoundCheck:
            if (Ctx.B.GetSoundCheck != NULL)
                Ctx.B.SetSoundCheck(NextOf(Ctx.B.SoundCheckName, Ctx.B.GetSoundCheck(), Left));
            break;

        case kRow_Eq:
            if (Ctx.B.GetEq != NULL) Ctx.B.SetEq(NextOf(Ctx.B.EqName, Ctx.B.GetEq(), Left));
            break;

        case kRow_Mono:
            if (Ctx.B.GetMono != NULL) Ctx.B.SetMono(!Ctx.B.GetMono());
            break;

        case kRow_Speed:
            if (Ctx.B.GetSpeed != NULL)
            {
                const unsigned s = Ctx.B.GetSpeed();
                Ctx.B.SetSpeed((uint16_t)(Left ? (s > 750 ? s - 25 : 750) : Right ? (s < 1500 ? s + 25 : 1500) : 1000));
            }
            break;

        case kRow_AutoPause:
            if (Ctx.B.GetAutoPause != NULL) Ctx.B.SetAutoPause(!Ctx.B.GetAutoPause());
            break;

        default:
            break;
    }
}

// ---------------------------------------------------------------------------
// Pairing (scan) screen
// ---------------------------------------------------------------------------
static void GetScanRow(size_t Index, char *pName, size_t NameSize, char *pValue, size_t ValueSize,
                       const AudioUIBtStatus_t *pBt, const AudioUIMusicStatus_t *pMusic)
{
    (void)pValue; (void)ValueSize; (void)pBt; (void)pMusic;
    char Raw[kAudioUI_NameLength] = "";
    if (Ctx.B.GetFoundName((uint8_t)Index, Raw)) Sanitize(Raw, pName, NameSize);
}

static void DrawScan(const AudioUIBtStatus_t *pBt)
{
    const bool Searching = pBt->Power == kAudioUI_BtStarting || pBt->Link == kAudioUI_LinkScanning;
    if (pBt->NumFound > 0)
    {
        if (Ctx.ScanSelected >= pBt->NumFound) Ctx.ScanSelected = pBt->NumFound - 1;
        ShowList(pBt->NumFound, Ctx.ScanSelected, false, GetScanRow, pBt, NULL);
        SetHint(Searching ? "Searching...  A: Pair" : "A: Pair   B: Back");
        return;
    }
    if (pBt->Power == kAudioUI_BtOff || pBt->Power == kAudioUI_BtStopping)
    {
        ShowMessage(pBt->Message[0] ? pBt->Message : "Bluetooth is off");
        SetHint("A: Try again   B: Back");
        return;
    }
    if (Searching)
    {
        ShowMessage("Searching...\n\nPut AirPods in the case,\nopen the lid, and hold\nthe button on the back");
        SetHint("until the light flashes white");
        return;
    }
    ShowMessage("No headphones found");
    SetHint("A: Search again   B: Back");
}

static void ScanButton(Button_t Button, const AudioUIBtStatus_t *pBt)
{
    if (Button == kButton_B)
    {
        GoToRow(kRow_PairNew);
        return;
    }
    if (pBt->NumFound > 0)
    {
        if (Button == kButton_Up)
            Ctx.ScanSelected = Ctx.ScanSelected == 0 ? (size_t)pBt->NumFound - 1 : Ctx.ScanSelected - 1;
        else if (Button == kButton_Down)
            Ctx.ScanSelected = (Ctx.ScanSelected + 1) % pBt->NumFound;
        else if (Button == kButton_A)
        {
            Ctx.B.PairFound((uint8_t)Ctx.ScanSelected);
            GoToRow(kRow_Headphones);
        }
        return;
    }
    if (Button == kButton_A && pBt->Link != kAudioUI_LinkScanning)
    {
        if (pBt->Power == kAudioUI_BtOff) Ctx.B.SetBtEnabled(true);
        Ctx.B.StartScan();
    }
}

// ---------------------------------------------------------------------------
// Saved devices screen
// ---------------------------------------------------------------------------
static void GetDeviceRow(size_t Index, char *pName, size_t NameSize, char *pValue, size_t ValueSize,
                         const AudioUIBtStatus_t *pBt, const AudioUIMusicStatus_t *pMusic)
{
    (void)pMusic;
    char Raw[kAudioUI_NameLength] = "";
    if (Ctx.B.GetSavedName != NULL && Ctx.B.GetSavedName((uint8_t)Index, Raw))
    {
        Ctx.RowIsName = true;                           // as named, in the name font
        OSD_NameText(Raw, pName, NameSize, false);
    }
    (void)pValue; (void)ValueSize; (void)pBt;
}

static void DrawDevices(const AudioUIBtStatus_t *pBt)
{
    if (pBt->NumSaved == 0 || Ctx.B.GetSavedName == NULL)
    {
        ShowMessage("No saved devices\n\nUse Pair New to add\nheadphones, a speaker\nor a car stereo");
        SetHint("B: Back");
        return;
    }
    if (Ctx.DevSelected >= pBt->NumSaved) Ctx.DevSelected = pBt->NumSaved - 1;
    // Full names (no value column); the selected one's state is in the hint.
    ShowList(pBt->NumSaved, Ctx.DevSelected, false, GetDeviceRow, pBt, NULL);
    const bool Current = Ctx.DevSelected == 0 && pBt->Power == kAudioUI_BtOn;
    if (Ctx.DevConfirm != SIZE_MAX) SetHint("START again: Forget it   B: Keep it");
    else if (Current && pBt->Link == kAudioUI_LinkConnected) SetHint("Connected   START: Forget   B: Back");
    else if (Current && pBt->Link == kAudioUI_LinkConnecting) SetHint("Connecting...   START: Forget");
    else SetHint("A: Connect   START: Forget   B: Back");
}

static void DevicesButton(Button_t Button, const AudioUIBtStatus_t *pBt)
{
    const size_t Count = pBt->NumSaved;
    if (Button == kButton_B)
    {
        if (Ctx.DevConfirm != SIZE_MAX) Ctx.DevConfirm = SIZE_MAX;
        else GoToRow(kRow_Devices);
        return;
    }
    if (Count == 0) return;
    if (Button == kButton_Up || Button == kButton_Down)
    {
        Ctx.DevConfirm = SIZE_MAX;
        Ctx.DevSelected = Button == kButton_Up ? (Ctx.DevSelected == 0 ? Count - 1 : Ctx.DevSelected - 1)
                                               : (Ctx.DevSelected + 1) % Count;
        return;
    }
    if (Button == kButton_A && Ctx.B.ConnectSavedAt != NULL)
    {
        Ctx.DevConfirm = SIZE_MAX;
        char Raw[kAudioUI_NameLength] = "";
        char Name[kAudioUI_NameLength + 48];
        if (Ctx.B.GetSavedName != NULL) (void)Ctx.B.GetSavedName((uint8_t)Ctx.DevSelected, Raw);
        Ctx.B.ConnectSavedAt((uint8_t)Ctx.DevSelected);     // turns Bluetooth on if needed
        char Clean[kAudioUI_NameLength];
        Sanitize(Raw, Clean, sizeof(Clean));            // the hint line uses the menu font
        snprintf(Name, sizeof(Name), Tr("Connecting: %s"), Clean);
        Toast(Name);
        Ctx.DevSelected = 0;                                // it moves to the top
    }
}

static void DevicesStart(void)
{
    AudioUIBtStatus_t Bt;
    Ctx.B.GetBtStatus(&Bt);
    if (Bt.NumSaved == 0 || Ctx.B.ForgetSavedAt == NULL) return;
    if (Ctx.DevConfirm == Ctx.DevSelected)
    {
        Ctx.B.ForgetSavedAt((uint8_t)Ctx.DevSelected);
        Ctx.DevConfirm = SIZE_MAX;
        if (Ctx.DevSelected > 0) --Ctx.DevSelected;
        Toast("Device forgotten");
    }
    else Ctx.DevConfirm = Ctx.DevSelected;
}

// ---------------------------------------------------------------------------
// Music library screen
// ---------------------------------------------------------------------------
static void GetLibRow(size_t Index, char *pName, size_t NameSize, char *pValue, size_t ValueSize,
                      const AudioUIBtStatus_t *pBt, const AudioUIMusicStatus_t *pMusic)
{
    (void)pValue; (void)ValueSize; (void)pBt; (void)pMusic;
    NameTitle(Ctx.B.NameAt(Index), Ctx.B.TitleAt != NULL ? Ctx.B.TitleAt(Index) : NULL,
              Ctx.B.IsDirectory(Index), pName, NameSize);
}

static void OpenLibrary(void)
{
    size_t Count = 0;
    Ctx.LibError = Ctx.B.OpenLibrary(&Count);
    Ctx.LibCount = Ctx.LibError == ESP_OK ? Count : 0;
    Ctx.LibSelected = (Ctx.LibResume != SIZE_MAX && Ctx.LibResume < Ctx.LibCount) ? Ctx.LibResume : 0;
    Ctx.LibResume = SIZE_MAX;
    Ctx.LibOpen = true;
}

static void SetLibResult(esp_err_t Result, size_t Count, size_t Selected)
{
    Ctx.LibError = Result;
    Ctx.LibCount = Result == ESP_OK ? Count : 0;
    Ctx.LibSelected = Selected < Ctx.LibCount ? Selected : 0;
}

static void DrawLibrary(const AudioUIMusicStatus_t *pMusic)
{
    if (!Ctx.LibOpen) OpenLibrary();

    if (Ctx.LibError != ESP_OK)
    {
        char Text[160];
        const int Errno = Ctx.B.GetLibraryErrno != NULL ? Ctx.B.GetLibraryErrno() : 0;
        snprintf(Text, sizeof(Text), "%s\n\n%s\nERRNO %d", SdErrorText(Ctx.LibError),
                 esp_err_to_name(Ctx.LibError), Errno);
        ShowMessage(Text);      // e.g. "COULD NOT READ SD CARD / ESP_ERR_NO_MEM / ERRNO 0"
        SetHint("A: Retry   B: Back");
        return;
    }
    if (Ctx.LibCount == 0)
    {
        ShowMessage(Ctx.B.AtRoot() ? "No music yet\n\nPut MP3 files in a\nfolder called MUSIC\non the SD card" : "Empty folder");
        SetHint("A: Refresh   B: Back");
        return;
    }
    ShowList(Ctx.LibCount, Ctx.LibSelected, false, GetLibRow, NULL, pMusic);

    if (pMusic->Message[0] != '\0') SetHint(pMusic->Message);
    else
    {
        snprintf(HintText, sizeof(HintText), Ctx.B.IsDirectory(Ctx.LibSelected)
                 ? Tr("%u/%u  A: Open  SELECT: Shuffle folder  START: Add to playlist")
                 : Tr("%u/%u  A: Play  SELECT: Shuffle folder  START: Add to playlist"),
                 (unsigned)(Ctx.LibSelected + 1), (unsigned)Ctx.LibCount);
        SetHint(HintText);
    }
}

static void LeaveLibrary(void)
{
    Ctx.B.CloseLibrary();
    Ctx.LibOpen = false;
    GoToRow(kRow_Library);
}

static void LibraryButton(Button_t Button)
{
    if (Ctx.LibError != ESP_OK || Ctx.LibCount == 0)
    {
        if (Button == kButton_A) OpenLibrary();
        else if (Button == kButton_B)
        {
            if (Ctx.LibError == ESP_OK && !Ctx.B.AtRoot())
            {
                size_t Count = 0, Selected = 0;
                const esp_err_t Result = Ctx.B.Parent(&Count, &Selected);
                SetLibResult(Result, Count, Selected);
            }
            else LeaveLibrary();
        }
        return;
    }

    switch (Button)
    {
        case kButton_Up:
            Ctx.LibSelected = Ctx.LibSelected == 0 ? Ctx.LibCount - 1 : Ctx.LibSelected - 1;
            break;
        case kButton_Down:
            Ctx.LibSelected = (Ctx.LibSelected + 1) % Ctx.LibCount;
            break;
        case kButton_A:
            if (Ctx.B.IsDirectory(Ctx.LibSelected))
            {
                size_t Count = 0;
                const esp_err_t Result = Ctx.B.Enter(Ctx.LibSelected, &Count);
                SetLibResult(Result, Count, 0);
            }
            else if (Ctx.B.PlayIndex(Ctx.LibSelected) == ESP_OK)
            {
                GoNowPlaying(kScreen_Library);
            }
            // else: the reason shows in the hint line
            break;
        case kButton_B:
            if (!Ctx.B.AtRoot())
            {
                size_t Count = 0, Selected = 0;
                const esp_err_t Result = Ctx.B.Parent(&Count, &Selected);
                SetLibResult(Result, Count, Selected);
            }
            else LeaveLibrary();
            break;
        default:
            break;
    }
}

// SELECT on a folder: play it (and the folders in it) shuffled. On a song: the
// folder it's in.
static void LibraryShuffle(void)
{
    if (Ctx.LibError != ESP_OK || Ctx.LibCount == 0 || Ctx.B.CatalogDir == NULL) return;
    const char *pName = Ctx.B.NameAt(Ctx.LibSelected);
    if (pName == NULL) return;
    const int n = Ctx.B.IsDirectory(Ctx.LibSelected)
        ? snprintf(Ctx.AddPath, sizeof(Ctx.AddPath), "%s/%s", Ctx.B.CatalogDir(), pName)
        : snprintf(Ctx.AddPath, sizeof(Ctx.AddPath), "%s", Ctx.B.CatalogDir());
    if (n <= 0 || (size_t)n >= sizeof(Ctx.AddPath)) Toast("Name too long");
    else ShuffleFolder(Ctx.AddPath);
}

// Choose a playlist for AddPath.
static void OpenAddTo(void)
{
    Ctx.AddReturn = Ctx.Screen;
    Ctx.AddLoaded = false;
    Ctx.AddSelected = 0;
    Ctx.Screen = kScreen_AddTo;
}

// START on a song or folder: choose a playlist for it.
static void LibraryStart(void)
{
    if (Ctx.LibError != ESP_OK || Ctx.LibCount == 0 || Ctx.B.CatalogDir == NULL) return;
    const char *pName = Ctx.B.NameAt(Ctx.LibSelected);
    if (pName == NULL) return;
    const int n = snprintf(Ctx.AddPath, sizeof(Ctx.AddPath), "%s/%s", Ctx.B.CatalogDir(), pName);
    if (n <= 0 || (size_t)n >= sizeof(Ctx.AddPath))
    {
        Toast("Name too long");
        return;
    }
    Ctx.AddFolder = Ctx.B.IsDirectory(Ctx.LibSelected);
    OpenAddTo();
}

// ---------------------------------------------------------------------------
// Artists, albums, songs, genres and years
// ---------------------------------------------------------------------------
static AudioUIBrowseState_t BrowseState(uint32_t *pDone, uint32_t *pTotal, esp_err_t *pError)
{
    *pDone = *pTotal = 0;
    *pError = ESP_OK;
    return Ctx.B.BrowseState(pDone, pTotal, pError);
}

// New songs are still being read, and there's progress to show.
static bool BrowseMoved(void)
{
    if (Ctx.Screen != kScreen_Browse) return false;
    uint32_t Done, Total;
    esp_err_t Error;
    const AudioUIBrowseState_t State = BrowseState(&Done, &Total, &Error);
    if (State != Ctx.BrState) return true;
    return Done != Ctx.BrDone && State < kAudioUI_BrowseReady && Now_ms() - Ctx.BrShownAt >= kBrowseProgress_ms;
}

static void GetBrowseRow(size_t Index, char *pName, size_t NameSize, char *pValue, size_t ValueSize,
                         const AudioUIBtStatus_t *pBt, const AudioUIMusicStatus_t *pMusic)
{
    (void)pBt; (void)pMusic;
    char Name[112];
    uint32_t Songs = 0;
    Ctx.RowIsName = true;
    if (!Ctx.B.BrowseRow(Index, Name, sizeof(Name), &Songs))
    {
        snprintf(pName, NameSize, "?");
        return;
    }
    OSD_NameText(Name, pName, NameSize, false);
    if (Songs == 0) return;
    Ctx.RowHasCount = true;
    snprintf(pValue, ValueSize, "%u", (unsigned)Songs);
}

static void DrawBrowse(const AudioUIMusicStatus_t *pMusic)
{
    uint32_t Done, Total;
    esp_err_t Error;
    Ctx.BrState = BrowseState(&Done, &Total, &Error);
    Ctx.BrDone = Done;
    Ctx.BrShownAt = Now_ms();
    size_t Count = 0;
    switch (Ctx.BrState)
    {
        case kAudioUI_BrowseChecking:
            ShowMessage("Looking for new songs...");
            SetHint("B: Back");
            return;
        case kAudioUI_BrowseReading:
            snprintf(HintText, sizeof(HintText), "%s\n\n%u/%u", Tr("Reading songs..."), (unsigned)Done, (unsigned)Total);
            ShowMessage(HintText);
            SetHint("Only new songs are read. B: Back (reading goes on)");
            return;
        case kAudioUI_BrowseSorting:
            snprintf(HintText, sizeof(HintText), "%s\n\n%u/%u", Tr("Sorting songs..."), (unsigned)Done, (unsigned)Total);
            ShowMessage(HintText);
            SetHint("B: Back");
            return;
        case kAudioUI_BrowseEmpty:
            ShowMessage("No music yet\n\nPut MP3 files in a\nfolder called MUSIC\non the SD card");
            SetHint("A: Refresh   B: Back");
            return;
        case kAudioUI_BrowseReady:
            Count = Ctx.B.BrowseCount();
            Error = ESP_FAIL;
            break;
        case kAudioUI_BrowseFailed:
            break;
    }
    if (Count == 0)
    {
        ShowMessage(Error == ESP_ERR_INVALID_SIZE ? Tr("The SD card is full") : SdErrorText(Error));
        SetHint("A: Retry   B: Back");
        return;
    }
    if (Ctx.BrSelected >= Count) Ctx.BrSelected = Count - 1;
    const bool Songs = Ctx.B.BrowseIsSongs();
    ShowList(Count, Ctx.BrSelected, !Songs, GetBrowseRow, NULL, pMusic);

    if (Ctx.ComboSince != 0 || Ctx.ToastUntil != 0 || pMusic->Message[0] != '\0')
    {
        SetHint(pMusic->Message);
        return;
    }
    // "ARTIST  3/120  A: Play ...", in the name font.
    char Artist[64], Clean[64];
    Ctx.B.BrowseArtist(Ctx.BrSelected, Artist, sizeof(Artist));
    OSD_NameText(Artist, Clean, sizeof(Clean), false);
    int n = snprintf(HintText, sizeof(HintText), "%s%s", Clean, Clean[0] != '\0' ? "  " : "");
    n += snprintf(HintText + n, sizeof(HintText) - (size_t)n, Songs
                  ? Tr("%u/%u  A: Play  SELECT: Shuffle  START: Add to playlist")
                  : Tr("%u/%u  A: Open  SELECT: Shuffle"), (unsigned)(Ctx.BrSelected + 1), (unsigned)Count);
    if (n < (int)sizeof(HintText) && Ctx.B.BrowseCanSwapName())
        n += snprintf(HintText + n, sizeof(HintText) - (size_t)n, "  %s", Tr("START: First/last name"));
    if (n < (int)sizeof(HintText) && Count > kVisibleRows)
        snprintf(HintText + n, sizeof(HintText) - (size_t)n, "  %s", Tr("Left/Right: Jump"));
    HintFont(Clean[0] != '\0');
    SetText(Ctx.pHint, HintText);
}

static void LeaveBrowse(void)
{
    Ctx.B.BrowseRelease();
    GoToRow((Row_t)(kRow_Artists + Ctx.BrView));
}

static bool BrowseHasRows(void)
{
    uint32_t Done, Total;
    esp_err_t Error;
    return BrowseState(&Done, &Total, &Error) == kAudioUI_BrowseReady && Ctx.B.BrowseCount() > 0;
}

// Plays the song (and what's in its list), or shuffles the row's songs.
static void PlayFromBrowse(bool Shuffle)
{
    size_t Songs = 0;
    const esp_err_t Result = Ctx.B.BrowsePlay(Ctx.BrSelected, Shuffle, &Songs);
    if (Result == ESP_OK)
    {
        GoNowPlaying(kScreen_Browse);
        if (!Shuffle) return;
        char Text[128];
        snprintf(Text, sizeof(Text), Songs == 1 ? Tr("Shuffling %u song") : Tr("Shuffling %u songs"), (unsigned)Songs);
        Toast(Text);
        return;
    }
    AudioUIMusicStatus_t Music;
    Ctx.B.GetMusicStatus(&Music);
    if (Music.Message[0] == '\0') Toast(SdErrorText(Result));       // (else the hint line says why)
}

static void MoveInBrowse(int Dir)
{
    const size_t Count = Ctx.B.BrowseCount();
    if (Count == 0) return;
    Ctx.BrSelected = Dir < 0 ? (Ctx.BrSelected == 0 ? Count - 1 : Ctx.BrSelected - 1) : (Ctx.BrSelected + 1) % Count;
}

static void BrowseButton(Button_t Button)
{
    if (!BrowseHasRows())
    {
        uint32_t Done, Total;
        esp_err_t Error;
        const bool Busy = BrowseState(&Done, &Total, &Error) < kAudioUI_BrowseReady;
        if (Button == kButton_B) LeaveBrowse();
        else if (Button == kButton_A && !Busy) OpenBrowseScreen(Ctx.BrView);
        return;
    }
    switch (Button)
    {
        case kButton_Up:
        case kButton_Down:
            Ctx.ScrollDir = Button == kButton_Up ? -1 : 1;
            Ctx.ScrollNextAt = Now_ms() + kScrollHold_ms;
            MoveInBrowse(Ctx.ScrollDir);
            break;
        case kButton_Left:
        case kButton_Right:
            Ctx.BrSelected = Ctx.B.BrowseJump(Ctx.BrSelected, Button == kButton_Right);
            break;
        case kButton_A:
            if (Ctx.B.BrowseIsSongs()) PlayFromBrowse(false);
            else if (Ctx.B.BrowseEnter(Ctx.BrSelected) == ESP_OK) Ctx.BrSelected = 0;
            else Toast(SdErrorText(ESP_FAIL));
            break;
        case kButton_B:
            if (!Ctx.B.BrowseBack(&Ctx.BrSelected)) LeaveBrowse();
            break;
        default:
            break;
    }
}

// START on a song: choose a playlist for it. On an artist: sorted by first or
// last name.
static void BrowseStart(void)
{
    if (!BrowseHasRows()) return;
    if (Ctx.B.BrowseCanSwapName())
    {
        char Name[80], Text[128];
        const esp_err_t Result = Ctx.B.BrowseSwapName(Ctx.BrSelected, Name, sizeof(Name));
        snprintf(Text, sizeof(Text), Tr("Sorted as %s"), Name);
        Toast(Result == ESP_OK ? Text : Result == ESP_ERR_NOT_SUPPORTED ? "No other way to sort it" : SdErrorText(Result));
        return;
    }
    if (!Ctx.B.BrowseIsSongs()) return;
    if (Ctx.B.BrowseSongPath(Ctx.BrSelected, Ctx.AddPath, sizeof(Ctx.AddPath)) != ESP_OK)
    {
        Toast(SdErrorText(ESP_FAIL));
        return;
    }
    Ctx.AddFolder = false;
    OpenAddTo();
}

// UP/DOWN held: on through the list, stopping at its ends.
static void HandleScroll(void)
{
    if (Ctx.ScrollDir == 0) return;
    const uint16_t Bit = (uint16_t)(1u << (Ctx.ScrollDir > 0 ? kButton_Down : kButton_Up));
    if (!OSD_IsVisible() || (Button_GetHeld() & Bit) == 0 || Ctx.Screen != kScreen_Browse || Ctx.Locked)
    {
        Ctx.ScrollDir = 0;
        return;
    }
    const uint32_t Now = Now_ms();
    if ((int32_t)(Now - Ctx.ScrollNextAt) < 0 || !BrowseHasRows()) return;
    Ctx.ScrollNextAt = Now + kScrollRepeat_ms;
    if (Ctx.ScrollDir < 0 ? Ctx.BrSelected == 0 : Ctx.BrSelected + 1 >= Ctx.B.BrowseCount()) return;
    MoveInBrowse(Ctx.ScrollDir);
    Ctx.RenderValid = false;
}

// ---------------------------------------------------------------------------
// Lists of playlists (PLAYLISTS screen and "add to")
// ---------------------------------------------------------------------------
static void GetPlaylistRow(size_t Index, char *pName, size_t NameSize, char *pValue, size_t ValueSize,
                           const AudioUIBtStatus_t *pBt, const AudioUIMusicStatus_t *pMusic)
{
    (void)pBt; (void)pMusic;
    if (Index == 0)
    {
        snprintf(pName, NameSize, "%s", Tr("+ New playlist"));
        return;
    }
    Sanitize(Ctx.B.PlaylistName(Index - 1), pName, NameSize);
    const bool Confirm = Ctx.Screen == kScreen_Playlists && Ctx.PlConfirm == Index;
    if (Confirm) snprintf(pValue, ValueSize, "%s", Tr("Delete?"));
    else snprintf(pValue, ValueSize, "%u", (unsigned)Ctx.B.PlaylistSongCount(Index - 1));
}

static void LoadPlaylists(esp_err_t *pError, size_t *pSelected)
{
    size_t Count = 0;
    *pError = Ctx.B.RefreshPlaylists(&Count);
    Ctx.PlCount = *pError == ESP_OK ? Count : 0;
    if (*pSelected > Ctx.PlCount) *pSelected = Ctx.PlCount;
}

static void OpenPlaylistView(size_t Index)
{
    size_t Count = 0;
    const esp_err_t Result = Ctx.B.OpenPlaylist(Index, &Count);
    if (Result != ESP_OK)
    {
        Toast(SdErrorText(Result));
        return;
    }
    Ctx.PlOpen = Index;
    snprintf(Ctx.PlName, sizeof(Ctx.PlName), "%s", Ctx.B.PlaylistName(Index));
    Ctx.SongCount = Count;
    Ctx.SongSelected = kPlRow_PlayAll;
    Ctx.SongConfirm = SIZE_MAX;
    Ctx.Screen = kScreen_Playlist;
}

static void DrawPlaylists(void)
{
    if (!Ctx.PlLoaded)
    {
        LoadPlaylists(&Ctx.PlError, &Ctx.PlSelected);
        Ctx.PlLoaded = true;
    }
    if (Ctx.PlError != ESP_OK)
    {
        ShowMessage(SdErrorText(Ctx.PlError));
        SetHint("A: Retry   B: Back");
        return;
    }
    ShowList(Ctx.PlCount + 1, Ctx.PlSelected, true, GetPlaylistRow, NULL, NULL);
    if (Ctx.PlConfirm != SIZE_MAX) SetHint("START again: Delete it   B: Keep it");
    else if (Ctx.PlSelected == 0)
        SetHint(Ctx.PlCount == 0 ? "No playlists yet. A: Make one" : "A: Make a new playlist");
    else SetHint("A: Open   START: Delete");
}

static void PlaylistsButton(Button_t Button)
{
    if (Ctx.PlError != ESP_OK)
    {
        if (Button == kButton_A) Ctx.PlLoaded = false;
        else if (Button == kButton_B) { Ctx.B.ReleasePlaylists(); GoToRow(kRow_Playlists); }
        return;
    }
    const size_t Rows = Ctx.PlCount + 1;
    switch (Button)
    {
        case kButton_Up:
            Ctx.PlConfirm = SIZE_MAX;
            Ctx.PlSelected = Ctx.PlSelected == 0 ? Rows - 1 : Ctx.PlSelected - 1;
            break;
        case kButton_Down:
            Ctx.PlConfirm = SIZE_MAX;
            Ctx.PlSelected = (Ctx.PlSelected + 1) % Rows;
            break;
        case kButton_A:
            Ctx.PlConfirm = SIZE_MAX;
            if (Ctx.PlSelected == 0)
            {
                size_t Index = 0;
                const esp_err_t Result = Ctx.B.CreatePlaylist(&Index);
                Ctx.PlLoaded = false;
                if (Result == ESP_OK) OpenPlaylistView(Index);
                else Toast(Result == ESP_ERR_NO_MEM ? "Too many playlists" : "Could not make a playlist");
            }
            else OpenPlaylistView(Ctx.PlSelected - 1);
            break;
        case kButton_B:
            if (Ctx.PlConfirm != SIZE_MAX) Ctx.PlConfirm = SIZE_MAX;
            else
            {
                Ctx.B.ReleasePlaylists();
                GoToRow(kRow_Playlists);
            }
            break;
        default:
            break;
    }
}

static void PlaylistsStart(void)
{
    if (Ctx.PlError != ESP_OK || Ctx.PlSelected == 0) return;
    if (Ctx.PlConfirm != Ctx.PlSelected)
    {
        Ctx.PlConfirm = Ctx.PlSelected;
        return;
    }
    char Name[64];
    Sanitize(Ctx.B.PlaylistName(Ctx.PlSelected - 1), Name, sizeof(Name));
    const esp_err_t Result = Ctx.B.DeletePlaylist(Ctx.PlSelected - 1);
    Ctx.PlConfirm = SIZE_MAX;
    Ctx.PlLoaded = false;
    char Text[160];
    snprintf(Text, sizeof(Text), Result == ESP_OK ? Tr("Deleted %s") : Tr("Could not delete %s"), Name);
    Toast(Text);
}

// "Add to playlist" picker
static void DrawAddTo(void)
{
    if (!Ctx.AddLoaded)
    {
        LoadPlaylists(&Ctx.AddError, &Ctx.AddSelected);
        Ctx.AddLoaded = true;
    }
    if (Ctx.AddError != ESP_OK)
    {
        ShowMessage(SdErrorText(Ctx.AddError));
        SetHint("A: Retry   B: Back");
        return;
    }
    ShowList(Ctx.PlCount + 1, Ctx.AddSelected, true, GetPlaylistRow, NULL, NULL);
    char What[64];
    SanitizeTitle(Ctx.AddPath, Ctx.AddFolder, What, sizeof(What));
    snprintf(HintText, sizeof(HintText), Ctx.AddFolder ? Tr("Add folder %s to...  A: Add  B: Cancel")
                                                       : Tr("Add %s to...  A: Add  B: Cancel"), What);
    SetHint(HintText);
}

static void AddToButton(Button_t Button)
{
    if (Button == kButton_B)
    {
        Ctx.Screen = Ctx.AddReturn;
        return;
    }
    if (Ctx.AddError != ESP_OK)
    {
        if (Button == kButton_A) Ctx.AddLoaded = false;
        return;
    }
    const size_t Rows = Ctx.PlCount + 1;
    if (Button == kButton_Up) Ctx.AddSelected = Ctx.AddSelected == 0 ? Rows - 1 : Ctx.AddSelected - 1;
    else if (Button == kButton_Down) Ctx.AddSelected = (Ctx.AddSelected + 1) % Rows;
    if (Button != kButton_A) return;

    size_t Index = Ctx.AddSelected - 1;
    if (Ctx.AddSelected == 0)
    {
        const esp_err_t Made = Ctx.B.CreatePlaylist(&Index);
        if (Made != ESP_OK)
        {
            Ctx.AddLoaded = false;
            Toast(Made == ESP_ERR_NO_MEM ? "Too many playlists" : "Could not make a playlist");
            return;
        }
    }
    char Name[48];
    Sanitize(Ctx.B.PlaylistName(Index), Name, sizeof(Name));
    size_t Added = 0;
    const esp_err_t Result = Ctx.B.AddToPlaylist(Index, Ctx.AddPath, Ctx.AddFolder, &Added);
    char Text[160];
    if (Result == ESP_OK && Added > 0)
        snprintf(Text, sizeof(Text), Added == 1 ? Tr("Added %u song to %s") : Tr("Added %u songs to %s"), (unsigned)Added, Name);
    else if (Result == ESP_OK)
        snprintf(Text, sizeof(Text), Ctx.AddFolder ? Tr("No new songs for %s") : Tr("Already in %s"), Name);
    else if (Result == ESP_ERR_NO_MEM)
        snprintf(Text, sizeof(Text), Tr("%s is full"), Name);
    else
        snprintf(Text, sizeof(Text), Tr("Could not save %s"), Name);
    Toast(Text);
    Ctx.AddLoaded = false;
    Ctx.Screen = Ctx.AddReturn;
}

// ---------------------------------------------------------------------------
// One playlist
// ---------------------------------------------------------------------------
static void GetSongRow(size_t Index, char *pName, size_t NameSize, char *pValue, size_t ValueSize,
                       const AudioUIBtStatus_t *pBt, const AudioUIMusicStatus_t *pMusic)
{
    (void)pValue; (void)ValueSize; (void)pBt; (void)pMusic;
    if (Index == kPlRow_PlayAll)
    {
        snprintf(pName, NameSize, ShuffleOn() ? Tr("Play all (%u) shuffled") : Tr("Play all (%u)"), (unsigned)Ctx.SongCount);
        return;
    }
    if (Index == kPlRow_Rename)
    {
        snprintf(pName, NameSize, "%s", Tr("Rename"));
        return;
    }
    char Title[112];
    const size_t Song = Index - kPlRow_FirstSong;
    NameTitle(Ctx.B.PlaylistSongAt(Song), Ctx.B.PlaylistSongTitle != NULL ? Ctx.B.PlaylistSongTitle(Song) : NULL,
              false, Title, sizeof(Title));
    if (Ctx.SongConfirm == Index) snprintf(pName, NameSize, Tr("Remove? %s"), Title);
    else snprintf(pName, NameSize, "%s", Title);
}

static void DrawPlaylist(void)
{
    ShowList(Ctx.SongCount + kPlRow_FirstSong, Ctx.SongSelected, false, GetSongRow, NULL, NULL);
    char Name[64];
    Sanitize(Ctx.PlName, Name, sizeof(Name));
    if (Ctx.SongConfirm != SIZE_MAX) SetHint("START again: Remove it   B: Keep it");
    else if (Ctx.SongSelected == kPlRow_Rename) SetHint("A: Give it a new name");
    else if (Ctx.SongSelected == kPlRow_PlayAll)
    {
        if (Ctx.SongCount == 0) snprintf(HintText, sizeof(HintText), Tr("%s is empty: add songs in Songs with START"), Name);
        else snprintf(HintText, sizeof(HintText), Tr("%s  A: Play  SELECT: Shuffle"), Name);
        SetHint(HintText);
    }
    else SetHint("A: Play from here   SELECT: Shuffle   START: Remove");
}

static void PlayFromPlaylist(size_t Song, bool Shuffle)
{
    if (Ctx.SongCount == 0)
    {
        Toast("The playlist is empty");
        return;
    }
    if (Ctx.B.PlayPlaylist(Song, Shuffle) == ESP_OK)
    {
        GoNowPlaying(kScreen_Playlist);
        return;
    }
    AudioUIMusicStatus_t Music;
    Ctx.B.GetMusicStatus(&Music);
    Toast(Music.Message[0] != '\0' ? Music.Message : "Could not play the playlist");
}

static char Capital(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - ('a' - 'A')) : c;
}

static char Small(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c;
}

static size_t LetterCount(const char *p)
{
    size_t Count = 0;
    for (; *p != '\0'; p += OSD_LetterBytes(p)) ++Count;
    return Count;
}

// Where the character before this one starts.
static size_t LetterBefore(const char *pName, size_t At)
{
    size_t Before = 0;
    for (size_t k = 0; k < At; k += OSD_LetterBytes(&pName[k])) Before = k;
    return Before;
}

// Characters a name can grow to here (one from a computer may be longer).
static size_t MaxName(void)
{
    return Ctx.B.MaxPlaylistName != 0 ? Ctx.B.MaxPlaylistName : 20;
}

static void StartRename(void)
{
    // The name as it is. Letters that can't be typed here (given on a
    // computer: Korean, accents...) can be stepped over or erased.
    Ctx.SmallLetters = false;
    snprintf(Ctx.Name, sizeof(Ctx.Name), "%s", Ctx.PlName);
    Ctx.NameLength = strlen(Ctx.Name);
    Ctx.Cursor = Ctx.NameLength;
    if (LetterCount(Ctx.Name) >= MaxName()) Ctx.Cursor = LetterBefore(Ctx.Name, Ctx.NameLength);     // full
    Ctx.Screen = kScreen_Rename;
}

static void PlaylistButton(Button_t Button)
{
    const size_t Rows = Ctx.SongCount + kPlRow_FirstSong;
    switch (Button)
    {
        case kButton_Up:
            Ctx.SongConfirm = SIZE_MAX;
            Ctx.SongSelected = Ctx.SongSelected == 0 ? Rows - 1 : Ctx.SongSelected - 1;
            break;
        case kButton_Down:
            Ctx.SongConfirm = SIZE_MAX;
            Ctx.SongSelected = (Ctx.SongSelected + 1) % Rows;
            break;
        case kButton_A:
            Ctx.SongConfirm = SIZE_MAX;
            if (Ctx.SongSelected == kPlRow_PlayAll) PlayFromPlaylist(AUDIO_UI_START_ANY, false);
            else if (Ctx.SongSelected == kPlRow_Rename) StartRename();
            else PlayFromPlaylist(Ctx.SongSelected - kPlRow_FirstSong, false);
            break;
        case kButton_B:
            if (Ctx.SongConfirm != SIZE_MAX) Ctx.SongConfirm = SIZE_MAX;
            else
            {
                Ctx.B.ClosePlaylist();
                OpenPlaylistsScreen();
                Ctx.PlSelected = Ctx.PlOpen + 1;
            }
            break;
        default:
            break;
    }
}

static void PlaylistStart(void)
{
    if (Ctx.SongSelected < kPlRow_FirstSong) return;
    if (Ctx.SongConfirm != Ctx.SongSelected)
    {
        Ctx.SongConfirm = Ctx.SongSelected;
        return;
    }
    const esp_err_t Result = Ctx.B.RemoveFromPlaylist(Ctx.SongSelected - kPlRow_FirstSong);
    Ctx.SongConfirm = SIZE_MAX;
    if (Result != ESP_OK)
    {
        Toast("Could not save the playlist");
        return;
    }
    --Ctx.SongCount;
    if (Ctx.SongSelected >= Ctx.SongCount + kPlRow_FirstSong) Ctx.SongSelected = Ctx.SongCount + kPlRow_FirstSong - 1;
    Toast("Removed");
}

// ---------------------------------------------------------------------------
// Renaming a playlist
// ---------------------------------------------------------------------------
static void DrawRename(void)
{
    // The letter being changed is shown in brackets: "JOG [M]IX". Of a long
    // name (given on a computer), the part around it.
    enum { kShown = 26, kAhead = 6 };
    size_t First = 0, Letters = 0;
    for (size_t k = 0; k < Ctx.Cursor; k += OSD_LetterBytes(&Ctx.Name[k])) ++Letters;
    const size_t Count = LetterCount(Ctx.Name);
    size_t Skip = Count > kShown && Letters + kAhead > kShown ? Letters + kAhead - kShown : 0;
    if (Count > kShown && Skip > Count - kShown) Skip = Count - kShown;
    for (size_t k = 0; k < Skip; ++k) First += OSD_LetterBytes(&Ctx.Name[First]);

    char Raw[160], Text[160];
    size_t n = (size_t)snprintf(Raw, sizeof(Raw), "%s%s", Tr("New name:\n\n"), Skip > 0 ? "..." : "");
    size_t At = First, Shown = 0;
    while (At < Ctx.NameLength && Shown < kShown)
    {
        const size_t Bytes = OSD_LetterBytes(&Ctx.Name[At]);
        if (n + Bytes + 8 > sizeof(Raw)) break;
        const bool Here = At == Ctx.Cursor;
        if (Here) Raw[n++] = '[';
        if (Here && Ctx.Name[At] == ' ') Raw[n++] = '_';
        else
        {
            memcpy(&Raw[n], &Ctx.Name[At], Bytes);
            n += Bytes;
        }
        if (Here) Raw[n++] = ']';
        At += Bytes;
        ++Shown;
    }
    snprintf(&Raw[n], sizeof(Raw) - n, "%s", At < Ctx.NameLength ? "..." : Ctx.Cursor == Ctx.NameLength ? "[_]" : "");
    // As the font can show it, line by line (OSD_NameText makes line ends spaces).
    n = (size_t)snprintf(Text, sizeof(Text), "%s", Tr("New name:\n\n"));
    OSD_NameText(&Raw[n], &Text[n], sizeof(Text) - n, false);
    ShowMessage(Text);
    SetHint("Up/Down: Letter  SELECT: Capital/small  Left/Right: Move  START: Erase  A: Save  B: Cancel");
}

static void RenameButton(Button_t Button)
{
    switch (Button)
    {
        case kButton_Up:
        case kButton_Down:
        {
            const size_t NumChars = sizeof(kNameChars) - 1;
            size_t Index = 0;
            if (Ctx.Cursor < Ctx.NameLength)
            {
                const char *p = strchr(kNameChars, Capital(Ctx.Name[Ctx.Cursor]));
                if (p == NULL || OSD_LetterBytes(&Ctx.Name[Ctx.Cursor]) > 1)
                {
                    // It couldn't be typed again: only START takes it away.
                    Toast("START erases this one");
                    break;
                }
                Index = (size_t)(p - kNameChars);
                Index = Button == kButton_Up ? (Index + 1) % NumChars : (Index + NumChars - 1) % NumChars;
            }
            else
            {
                if (LetterCount(Ctx.Name) >= MaxName() || Ctx.NameLength + 1 >= sizeof(Ctx.Name)) break;
                Index = Button == kButton_Up ? 1 : NumChars - 1;    // start at A (or the last symbol)
                Ctx.NameLength = Ctx.Cursor + 1;
                Ctx.Name[Ctx.NameLength] = '\0';
            }
            Ctx.Name[Ctx.Cursor] = Ctx.SmallLetters ? Small(kNameChars[Index]) : kNameChars[Index];
            break;
        }
        case kButton_Left:
            Ctx.Cursor = LetterBefore(Ctx.Name, Ctx.Cursor);
            break;
        case kButton_Right:
        {
            if (Ctx.Cursor >= Ctx.NameLength) break;
            const size_t Next = Ctx.Cursor + OSD_LetterBytes(&Ctx.Name[Ctx.Cursor]);
            if (Next < Ctx.NameLength || LetterCount(Ctx.Name) < MaxName()) Ctx.Cursor = Next;
            break;
        }
        case kButton_B:
            Ctx.Screen = kScreen_Playlist;
            break;
        case kButton_A:
        {
            if (strcmp(Ctx.Name, Ctx.PlName) == 0)
            {
                Ctx.Screen = kScreen_Playlist;      // nothing changed
                break;
            }
            size_t NewIndex = Ctx.PlOpen;
            const esp_err_t Result = Ctx.B.RenamePlaylist(Ctx.PlOpen, Ctx.Name, &NewIndex);
            if (Result == ESP_ERR_INVALID_STATE) { Toast("That name is already used"); break; }
            if (Result == ESP_ERR_INVALID_ARG) { Toast("Type a name first"); break; }
            if (Result != ESP_OK) Toast("Could not rename it");
            // Renaming rereads the list (closing the playlist): open it again.
            OpenPlaylistView(NewIndex);
            Ctx.SongSelected = kPlRow_Rename;
            if (Result == ESP_OK) Toast("Renamed");
            break;
        }
        default:
            break;
    }
}

// SELECT: capitals or small letters, for the letter at the cursor and the next.
static void RenameSelect(void)
{
    if (Ctx.Cursor < Ctx.NameLength)
    {
        char *p = &Ctx.Name[Ctx.Cursor];
        if (Capital(*p) != Small(*p)) Ctx.SmallLetters = *p == Capital(*p);
        else Ctx.SmallLetters = !Ctx.SmallLetters;
        *p = Ctx.SmallLetters ? Small(*p) : Capital(*p);
    }
    else Ctx.SmallLetters = !Ctx.SmallLetters;
    Toast(Ctx.SmallLetters ? "Small letters" : "Capitals");
}

static void RenameStart(void)
{
    // Erase the letter at the cursor (or the one before it at the end).
    if (Ctx.Cursor >= Ctx.NameLength) Ctx.Cursor = LetterBefore(Ctx.Name, Ctx.NameLength);
    if (Ctx.NameLength == 0) return;
    const size_t Bytes = OSD_LetterBytes(&Ctx.Name[Ctx.Cursor]);
    memmove(&Ctx.Name[Ctx.Cursor], &Ctx.Name[Ctx.Cursor + Bytes], Ctx.NameLength - Ctx.Cursor - Bytes + 1);
    Ctx.NameLength -= Bytes;
}

// ---------------------------------------------------------------------------
// NOW PLAYING (full screen)
// ---------------------------------------------------------------------------
static void DrawNowPlaying(const AudioUIMusicStatus_t *pMusic)
{
    static char Text[400];          // (only the display task draws)
    char Clean[96];
    const bool Stopped = pMusic->State == kAudioUI_MusicStopped;

    SetText(Ctx.pNpHeader, Tr("Now Playing"));
    const int Mode = RepeatMode();
    snprintf(Text, sizeof(Text), "%s%s", Ctx.Locked ? Tr("Locked") : Mode != 0 ? Tr("Repeat") : "",
             !Ctx.Locked && Mode == 2 ? " 1" : "");
    SetText(Ctx.pNpBadge, Text);

    // Title, then artist, album and source, each line only if there is one.
    lv_obj_t *Lines[] = {Ctx.pNpArtist, Ctx.pNpAlbum, Ctx.pNpSource};
    size_t Used = 0;
    if (Stopped) SetText(Ctx.pNpTitle, Tr("Nothing playing"));
    else
    {
        OSD_NameText(pMusic->Title, Text, sizeof(Text), false);
        SetText(Ctx.pNpTitle, Text);
        if (pMusic->Artist[0] != '\0')
        {
            OSD_NameText(pMusic->Artist, Text, sizeof(Text), false);
            SetText(Lines[Used++], Text);
        }
        if (pMusic->Album[0] != '\0')
        {
            OSD_NameText(pMusic->Album, Text, sizeof(Text), false);
            SetText(Lines[Used++], Text);
        }
        if (pMusic->Source[0] != '\0')
        {
            // (only the player's own words: a folder keeps its name)
            const bool OwnWords = strcmp(pMusic->Source, "All songs") == 0 || strcmp(pMusic->Source, "Playlist") == 0;
            OSD_NameText(OwnWords ? Tr(pMusic->Source) : pMusic->Source, Clean, sizeof(Clean), true);
            snprintf(Text, sizeof(Text), Tr("From %s"), Clean);
            SetText(Lines[Used++], Text);
        }
    }
    while (Used < ARRAY_SIZE(Lines)) SetText(Lines[Used++], "");

    // State line: what's happening, or the last message / toast.
    if (Ctx.ToastUntil != 0) snprintf(Text, sizeof(Text), "%s", Ctx.Toast);
    else if (pMusic->Message[0] != '\0' && pMusic->State != kAudioUI_MusicPlaying)
        Sanitize(Tr(pMusic->Message), Text, sizeof(Text));
    else if (Stopped) snprintf(Text, sizeof(Text), "%s", Tr("Stopped"));
    else
    {
        char Time[24];
        if (pMusic->Duration_s != 0)
            snprintf(Time, sizeof(Time), "%lu:%02lu/%lu:%02lu",
                     (unsigned long)(pMusic->Elapsed_s / 60), (unsigned long)(pMusic->Elapsed_s % 60),
                     (unsigned long)(pMusic->Duration_s / 60), (unsigned long)(pMusic->Duration_s % 60));
        else
            snprintf(Time, sizeof(Time), "%lu:%02lu",
                     (unsigned long)(pMusic->Elapsed_s / 60), (unsigned long)(pMusic->Elapsed_s % 60));
        snprintf(Text, sizeof(Text), "%s  %s  %u/%u",
                 pMusic->State == kAudioUI_MusicPlaying ? Tr("> Playing") : Tr("|| Paused"), Time,
                 (unsigned)pMusic->Track, (unsigned)pMusic->TrackCount);
    }
    SetText(Ctx.pNpState, Text);

    const AudioUIOutput_t Out = Ctx.B.GetOutput != NULL ? Ctx.B.GetOutput() : kAudioUI_OutputNone;
    snprintf(Text, sizeof(Text), "%s   %s", (Stopped ? ShuffleOn() : pMusic->Shuffle) ? Tr("Shuffle on") : Tr("Shuffle off"),
             Out == kAudioUI_OutputHeadphones ? Tr("Headphones") : Out == kAudioUI_OutputSpeaker ? Tr("Speaker") : "");
    SetText(Ctx.pNpInfo, Text);

    char Last[96];
    if (Ctx.ComboSince != 0)
        snprintf(Last, sizeof(Last), HoldText(), ComboSecondsLeft());
    else
        snprintf(Last, sizeof(Last), "%s", Ctx.Locked ? Tr("Hold SELECT+START: Unlock") : Tr("Hold SELECT+START: Lock"));
    if (Ctx.Locked)
        snprintf(Text, sizeof(Text), Tr("Buttons are locked\nThe volume wheel still works\nSELECT: Screen off\n%s"), Last);
    else if (Stopped)
        snprintf(Text, sizeof(Text), Tr("A: Pick music  B: Back\nSTART: Shuffle on/off\n\n%s"), Last);
    else
        snprintf(Text, sizeof(Text), Tr("A: Play/Pause  Down: Stop\nLeft/Right: Song (hold: skim)\n"
                                        "START: Shuffle  Up: Repeat\nSELECT: Screen off  B: Back\n%s"), Last);
    SetText(Ctx.pNpLegend, Text);
}

static void NowPlayingButton(Button_t Button, const AudioUIMusicStatus_t *pMusic)
{
    switch (Button)
    {
        case kButton_A:
            if (pMusic->State == kAudioUI_MusicStopped) OpenLibraryScreen();
            else Ctx.B.TogglePause();
            break;
        case kButton_Left:
        case kButton_Right:
            // Decided when it's let go (tap: previous/next) or held (skim):
            // see HandleSkim.
            if (pMusic->State == kAudioUI_MusicStopped || Ctx.B.Seek == NULL)
            {
                if (Button == kButton_Right) Ctx.B.Next();
                else if (Ctx.B.Previous != NULL) Ctx.B.Previous();
                break;
            }
            Ctx.SkimDir = Button == kButton_Right ? 1 : -1;
            Ctx.SkimDownAt = Now_ms();
            Ctx.SkimNextAt = Ctx.SkimDownAt + kSkimHold_ms;
            Ctx.Skimmed = false;
            break;
        case kButton_Up:
            if (pMusic->State == kAudioUI_MusicStopped || Ctx.B.SetRepeat == NULL) break;
            NextRepeat();
            char Text[80];
            snprintf(Text, sizeof(Text), "%s: %s", Tr("Repeat"), Tr(kRepeatNames[RepeatMode()]));
            Toast(Text);
            break;
        case kButton_Down:
            if (pMusic->State != kAudioUI_MusicStopped)
            {
                Ctx.B.Stop();
                Toast("Music stopped");
            }
            break;
        case kButton_B:
            Ctx.Screen = Ctx.ReturnScreen;
            // (A list freed while the menu was closed is read again: stay.)
            if (Ctx.Screen == kScreen_Library && !Ctx.LibOpen && Ctx.LibResume == SIZE_MAX) Ctx.Screen = kScreen_Root;
            break;
        default:
            break;
    }
}

// ---------------------------------------------------------------------------
// START / SELECT and the lock
// ---------------------------------------------------------------------------
// The menu only reports START and SELECT as held buttons, so they are read
// raw: a short press of one alone is a "click"; holding both for 3 seconds
// locks or unlocks.

static void ToggleLock(void)
{
    Ctx.Locked = !Ctx.Locked;
    if (Ctx.Locked)
    {
        if (Ctx.Screen != kScreen_NowPlaying) GoNowPlaying(Ctx.Screen);
        Toast("Locked");
    }
    else
    {
        SetScreenOff(false);
        Toast("Unlocked");
    }
}

static void OnStartClick(void)
{
    if (Ctx.Locked) return;
    if (Ctx.ScreenOff)
    {
        SetScreenOff(false);
        return;
    }
    switch (Ctx.Screen)
    {
        case kScreen_Root:
        case kScreen_MusicMenu:
        case kScreen_BtMenu:
        case kScreen_SoundMenu: GoNowPlaying(Ctx.Screen); break;
        case kScreen_Devices:   DevicesStart(); break;
        case kScreen_Library:   LibraryStart(); break;
        case kScreen_Browse:    BrowseStart(); break;
        case kScreen_Playlists: PlaylistsStart(); break;
        case kScreen_Playlist:  PlaylistStart(); break;
        case kScreen_Rename:    RenameStart(); break;
        case kScreen_NowPlaying: ToggleShuffle(); break;
        default: break;
    }
    Ctx.RenderValid = false;
}

static void OnSelectClick(void)
{
    if (Ctx.ScreenOff)
    {
        if (!Ctx.Locked) SetScreenOff(false);   // locked: stays dark in the pocket
        return;
    }
    if (Ctx.Screen == kScreen_NowPlaying) SetScreenOff(true);
    else if (Ctx.Screen == kScreen_Rename) RenameSelect();
    else if (Ctx.Screen == kScreen_Library || Ctx.Screen == kScreen_Browse || Ctx.Screen == kScreen_Playlist)
    {
        if (Ctx.Screen == kScreen_Library) LibraryShuffle();
        else if (Ctx.Screen == kScreen_Browse) { if (BrowseHasRows()) PlayFromBrowse(true); }
        else PlayFromPlaylist(AUDIO_UI_START_ANY, true);
        Ctx.RenderValid = false;
    }
}

// Held LEFT/RIGHT in NOW PLAYING skims: 10 seconds a step, 30 after holding a
// while. Let go without skimming: previous/next song.
static void HandleSkim(void)
{
    if (Ctx.SkimDir == 0) return;
    const uint16_t Bit = (uint16_t)(1u << (Ctx.SkimDir > 0 ? kButton_Right : kButton_Left));
    const bool Held = OSD_IsVisible() && (Button_GetHeld() & Bit) != 0 && Ctx.Screen == kScreen_NowPlaying &&
                      !Ctx.Locked;
    const uint32_t Now = Now_ms();
    if (!Held)
    {
        if (!Ctx.Skimmed && Ctx.Screen == kScreen_NowPlaying)
        {
            if (Ctx.SkimDir > 0) Ctx.B.Next();
            else if (Ctx.B.Previous != NULL) Ctx.B.Previous();
        }
        Ctx.SkimDir = 0;
        Ctx.RenderValid = false;
        return;
    }
    if ((int32_t)(Now - Ctx.SkimNextAt) < 0) return;
    const int Step = Now - Ctx.SkimDownAt < kSkimFast_ms ? kSkimStep_s : kSkimFastStep_s;
    Ctx.B.Seek(Ctx.SkimDir * Step);
    Ctx.Skimmed = true;
    Ctx.SkimNextAt = Now + kSkimRepeat_ms;
    Toast(Ctx.SkimDir > 0 ? ">> Skimming" : "<< Skimming");
    Ctx.RenderValid = false;
}

static void HandleStartSelect(void)
{
    if (!OSD_IsVisible())
    {
        // Held buttons aren't reported while the menu is closed.
        Ctx.PrevHeld = 0;
        if (Ctx.ComboSince != 0) Ctx.RenderValid = false;
        Ctx.ComboSince = 0;
        return;
    }
    const uint32_t Now = Now_ms();
    const uint16_t Held = Button_GetHeld();
    if (Ctx.Screen == kScreen_Quiz)
    {
        // Not used there. (Keys still down when it closes don't count, either.)
        Ctx.PrevHeld = Held;
        Ctx.StartSpoiled = Ctx.SelectSpoiled = true;
        return;
    }
    const bool Start = (Held & kBit_Start) != 0, Select = (Held & kBit_Select) != 0;
    const bool WasStart = (Ctx.PrevHeld & kBit_Start) != 0, WasSelect = (Ctx.PrevHeld & kBit_Select) != 0;
    Ctx.PrevHeld = Held;

    if (Start && !WasStart) { Ctx.StartDownAt = Now; Ctx.StartSpoiled = false; }
    if (Select && !WasSelect) { Ctx.SelectDownAt = Now; Ctx.SelectSpoiled = false; }
    if ((Held & kBit_OtherButtons) != 0)
    {
        Ctx.StartSpoiled = true;
        Ctx.SelectSpoiled = true;
    }

    if (Start && Select)
    {
        Ctx.StartSpoiled = Ctx.SelectSpoiled = true;
        if (Ctx.ComboSince == 0)
        {
            Ctx.ComboSince = Now;
            Ctx.ComboFired = false;
            Ctx.ComboShown = -1;
        }
        else if (!Ctx.ComboFired && Now - Ctx.ComboSince >= kComboHold_ms)
        {
            Ctx.ComboFired = true;
            ToggleLock();
        }
        if (Ctx.ComboFired)
        {
            // Done: show the result, not a countdown, until they let go.
            if (Ctx.ComboShown != 0) Ctx.RenderValid = false;
            Ctx.ComboShown = 0;
        }
        else if (ComboSecondsLeft() != Ctx.ComboShown)
        {
            Ctx.ComboShown = ComboSecondsLeft();
            Ctx.RenderValid = false;
        }
    }
    else if (Ctx.ComboSince != 0)
    {
        Ctx.ComboSince = 0;
        Ctx.RenderValid = false;
    }

    if (!Start && WasStart && !Ctx.StartSpoiled && Now - Ctx.StartDownAt < kClickMax_ms) OnStartClick();
    if (!Select && WasSelect && !Ctx.SelectSpoiled && Now - Ctx.SelectDownAt < kClickMax_ms) OnSelectClick();
}

// While locked, a stray press of the MENU button (it closes the menu by
// itself, in the FPGA) is undone by opening the menu again. When not locked,
// closing the menu turns the screen back on.
// Menu closed for a while (playing a game): free the song list and the
// playlist's titles, so the game and Bluetooth have the RAM. They're read
// again, cursor kept, when the menu shows them next.
static void ReleaseLists(void)
{
    if (Ctx.LibOpen)
    {
        Ctx.LibResume = Ctx.LibSelected;
        Ctx.B.CloseLibrary();
        Ctx.LibOpen = false;
        Ctx.LibCount = 0;
    }
    if (Ctx.B.ReleaseSongTitles != NULL) Ctx.B.ReleaseSongTitles();
    if (Ctx.B.BrowseRelease != NULL) Ctx.B.BrowseRelease();
    Ctx.RenderValid = false;
}

static void WatchMenu(void)
{
    if (OSD_IsVisible())
    {
        Ctx.HiddenSince = 0;
        Ctx.ListsReleased = false;
        return;
    }
    const uint32_t Now = Now_ms();
    if (Ctx.HiddenSince == 0) Ctx.HiddenSince = Now;
    if (!Ctx.Locked)
    {
        SetScreenOff(false);
        if (!Ctx.ListsReleased && Now - Ctx.HiddenSince >= kReleaseAfter_ms)
        {
            Ctx.ListsReleased = true;
            ReleaseLists();
        }
        return;
    }
    if (Now - Ctx.HiddenSince >= kReopenAfter_ms &&
        (Ctx.LastReopen == 0 || Now - Ctx.LastReopen >= kReopenEvery_ms) && Ctx.B.ReopenMenu != NULL)
    {
        Ctx.LastReopen = Now;
        Ctx.B.ReopenMenu();
    }
}

// ---------------------------------------------------------------------------
// OSD callbacks
// ---------------------------------------------------------------------------
static void LeaveQuiz(void)
{
    Ctx.B.QuizStop();
    QuizUI_Close();
    GoToRow(kRow_Quiz);
    Ctx.RenderValid = false;
}

static bool NeedsLoading(void)
{
    return (Ctx.Screen == kScreen_Library && !Ctx.LibOpen) || BrowseMoved() ||
           (Ctx.Screen == kScreen_Playlists && !Ctx.PlLoaded) ||
           (Ctx.Screen == kScreen_AddTo && !Ctx.AddLoaded);
}

OSD_Result_t AudioUI_Draw(void *pArg)
{
    if (pArg == NULL || ((Tab_DrawCtx_t *)pArg)->pScreen == NULL) return kOSD_Result_Err_NullDataPtr;
    const Tab_DrawCtx_t *pDraw = pArg;
    lv_obj_t *pScreen = pDraw->pScreen;

    if (Ctx.pStatus == NULL)
    {
        CreateObjects(pScreen, pDraw->AccentColor);
        Ctx.RenderValid = false;
    }
    if (!Ctx.HaveBackend)
    {
        ShowMessage("Audio not available");
        return kOSD_Result_Ok;
    }

    WatchMenu();
    HandleStartSelect();
    HandleSkim();
    HandleScroll();

    if (Ctx.Screen == kScreen_Quiz)
    {
        // Menu closed: the quiz waits (and its music stops).
        if (Ctx.HiddenSince != 0 && Now_ms() - Ctx.HiddenSince >= kReopenAfter_ms) Ctx.B.QuizPause();
        QuizUI_Draw(pScreen, pDraw->AccentColor, Ctx.B.QuizUpdate());
        return kOSD_Result_Ok;
    }

    // The game waits while NOW PLAYING is on screen, and while locked.
    const bool StopGame = Ctx.Locked || (Ctx.Screen == kScreen_NowPlaying && OSD_IsVisible());
    if (StopGame != Ctx.GameStopped && Ctx.B.SetGameStopped != NULL)
    {
        Ctx.GameStopped = StopGame;
        Ctx.B.SetGameStopped(StopGame);
    }
    if (Ctx.ToastUntil != 0 && (int32_t)(Now_ms() - Ctx.ToastUntil) >= 0)
    {
        Ctx.ToastUntil = 0;
        Ctx.RenderValid = false;
    }

    AudioUIBtStatus_t Bt;
    AudioUIMusicStatus_t Music;
    Ctx.B.GetBtStatus(&Bt);
    Ctx.B.GetMusicStatus(&Music);

    // Only touch LVGL objects when something changed.
    if (Ctx.RenderValid && Bt.Generation == Ctx.SeenBtGen && Music.Generation == Ctx.SeenMusicGen &&
        !NeedsLoading())
    {
        return kOSD_Result_Ok;
    }
    Ctx.SeenBtGen = Bt.Generation;
    Ctx.SeenMusicGen = Music.Generation;
    Ctx.RenderValid = true;

    ShowNowPlayingObjects(Ctx.Screen == kScreen_NowPlaying);
    switch (Ctx.Screen)
    {
        case kScreen_Root:
        case kScreen_MusicMenu:
        case kScreen_BtMenu:
        case kScreen_SoundMenu:  DrawMenu(&Bt, &Music); break;
        case kScreen_Scan:       DrawScan(&Bt); break;
        case kScreen_Devices:    DrawDevices(&Bt); break;
        case kScreen_Library:    DrawLibrary(&Music); break;
        case kScreen_Browse:     DrawBrowse(&Music); break;
        case kScreen_AddTo:      DrawAddTo(); break;
        case kScreen_Playlists:  DrawPlaylists(); break;
        case kScreen_Playlist:   DrawPlaylist(); break;
        case kScreen_Rename:     DrawRename(); break;
        case kScreen_NowPlaying: DrawNowPlaying(&Music); break;
        case kScreen_Quiz:       break;     // (above)
    }

    if (Ctx.ScreenOff)
    {
        lv_obj_clear_flag(Ctx.pBlackout, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(Ctx.pBlackout);
    }
    else lv_obj_add_flag(Ctx.pBlackout, LV_OBJ_FLAG_HIDDEN);
    return kOSD_Result_Ok;
}

OSD_Result_t AudioUI_OnButton(Button_t Button, ButtonState_t State, void *pArg)
{
    (void)pArg;
    if (State != kButtonState_Pressed || !Ctx.HaveBackend) return kOSD_Result_Ok;
    if (Ctx.Locked) return kOSD_Result_Ok;     // only SELECT+START (read in Draw) gets through
    Ctx.RenderValid = false;
    if (Ctx.ScreenOff)
    {
        SetScreenOff(false);                    // the first press only wakes the screen
        return kOSD_Result_Ok;
    }

    if (Ctx.Screen == kScreen_Quiz)
    {
        if (!QuizUI_OnButton(Button, &Ctx.B)) LeaveQuiz();
        return kOSD_Result_Ok;
    }

    AudioUIBtStatus_t Bt;
    AudioUIMusicStatus_t Music;
    Ctx.B.GetBtStatus(&Bt);
    Ctx.B.GetMusicStatus(&Music);

    switch (Ctx.Screen)
    {
        case kScreen_Root:
        case kScreen_MusicMenu:
        case kScreen_BtMenu:
        case kScreen_SoundMenu:  MenuButton(Button, &Bt, &Music); break;
        case kScreen_Scan:       ScanButton(Button, &Bt); break;
        case kScreen_Devices:    DevicesButton(Button, &Bt); break;
        case kScreen_Library:    LibraryButton(Button); break;
        case kScreen_Browse:     BrowseButton(Button); break;
        case kScreen_AddTo:      AddToButton(Button); break;
        case kScreen_Playlists:  PlaylistsButton(Button); break;
        case kScreen_Playlist:   PlaylistButton(Button); break;
        case kScreen_Rename:     RenameButton(Button); break;
        case kScreen_NowPlaying: NowPlayingButton(Button, &Music); break;
        case kScreen_Quiz:       break;     // (above)
    }
    return kOSD_Result_Ok;
}

uint16_t AudioUI_ClaimedButtons(void)
{
    if (Ctx.Locked || Ctx.ScreenOff || Ctx.Screen == kScreen_NowPlaying || Ctx.Screen == kScreen_Rename ||
        Ctx.Screen == kScreen_SoundMenu || Ctx.Screen == kScreen_Browse || Ctx.Screen == kScreen_Quiz)
        return (uint16_t)((1u << kButton_Left) | (1u << kButton_Right));
    return 0;
}

OSD_Result_t AudioUI_OnTransition(void *pArg)
{
    (void)pArg;
    if (Ctx.Screen == kScreen_Quiz) LeaveQuiz();
    if (Ctx.HaveBackend)
    {
        if (Ctx.LibOpen) Ctx.B.CloseLibrary();
        if (Ctx.B.BrowseRelease != NULL) Ctx.B.BrowseRelease();
        if (Ctx.B.ReleasePlaylists != NULL) Ctx.B.ReleasePlaylists();
    }
    SetScreenOff(false);
    Ctx.Locked = false;
    if (Ctx.GameStopped && Ctx.HaveBackend && Ctx.B.SetGameStopped != NULL) Ctx.B.SetGameStopped(false);
    Ctx.GameStopped = false;
    Ctx.LibOpen = false;
    Ctx.PlLoaded = false;
    Ctx.AddLoaded = false;
    Ctx.PlConfirm = Ctx.SongConfirm = SIZE_MAX;
    Ctx.Screen = kScreen_Root;
    Ctx.ComboSince = 0;
    Ctx.ToastUntil = 0;
    Ctx.RenderValid = false;
    DeleteObjects();
    return kOSD_Result_Ok;
}
