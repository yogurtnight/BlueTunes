#include "audio_ui.h"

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
    char Name[128], Value[32];
} ShownRow_t;
static ShownRow_t ShownRows[8];

enum {
    kVisibleRows = 5,
    kRowHeight = 12,
    kListX = 18,
    kListY = 44,
    kListW = 126,
    kNameW = 62,
    kValueX = 80,
    kValueW = 64,
    kHintY = 103,

    // MUSIC MODE covers the whole screen.
    kNpX = 6,
    kNpW = 148,
    kNpNameY = 16,              // title, artist, album, source: name font lines
    kNpNameStep = 12,

    // A name row (name font) is drawn this much higher than a menu row, and
    // its selection box is taller (accents above capitals, descenders).
    kNameRowRaise = 3,
    kNameBoxTop = 3,
    kNameBoxH = 13,
};

enum {
    kComboHold_ms = 3000,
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
    kScreen_Root,
    kScreen_Scan,
    kScreen_Devices,        // remembered Bluetooth devices
    kScreen_Library,
    kScreen_AddTo,          // pick a playlist for a song or folder
    kScreen_Playlists,
    kScreen_Playlist,       // one playlist's songs
    kScreen_Rename,
    kScreen_NowPlaying,     // MUSIC MODE
    kScreen_Sound,          // sound check, equalizer, mono, speed
} Screen_t;

typedef enum {
    kRow_Bluetooth,
    kRow_Headphones,
    kRow_PairNew,
    kRow_Devices,
    kRow_Music,
    kRow_ShuffleAll,
    kRow_Playlists,
    kRow_MusicMode,
    kRow_PlayPause,
    kRow_Next,
    kRow_StopMusic,
    kRow_Shuffle,
    kRow_Sound,
    kRow_GameSound,
    kRow_MuteGame,
    kRow_Aggressive,
    kRow_Forget,
    kRow_Memory,
    kNumRows,
} Row_t;

static const char *const kRowNames[kNumRows] = {
    [kRow_Bluetooth]  = "BLUETOOTH",
    [kRow_Headphones] = "DEVICE",
    [kRow_PairNew]    = "PAIR NEW",
    [kRow_Devices]    = "SAVED DEVICES",
    [kRow_Music]      = "MUSIC",
    [kRow_ShuffleAll] = "SHUFFLE ALL",
    [kRow_Playlists]  = "PLAYLISTS",
    [kRow_MusicMode]  = "MUSIC MODE",
    [kRow_PlayPause]  = "PLAY/PAUSE",
    [kRow_Next]       = "NEXT TRACK",
    [kRow_StopMusic]  = "STOP MUSIC",
    [kRow_Shuffle]    = "SHUFFLE",
    [kRow_Sound]      = "SOUND",
    [kRow_GameSound]  = "GAME SOUND",
    [kRow_MuteGame]   = "MUTE GAME",
    [kRow_Aggressive] = "AGGRESSIVE",
    [kRow_Forget]     = "FORGET",
    [kRow_Memory]     = "FREE RAM",
};

// Rows above the songs in a playlist
enum { kPlRow_PlayAll, kPlRow_Rename, kPlRow_FirstSong };

// Letters for naming a playlist (UP/DOWN cycles through them).
static const char kNameChars[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-'&!?.,()+#<>:/*\"";
enum { kMaxNameBuffer = 32 };

typedef struct {
    AudioUIBackend_t B;
    bool HaveBackend;

    Screen_t Screen;
    Screen_t ReturnScreen;          // where B goes from MUSIC MODE
    size_t RootSelected;
    size_t ScanSelected;
    size_t DevSelected;
    size_t SoundSelected;
    size_t DevConfirm;              // device waiting for a second START (SIZE_MAX: none)
    size_t LibSelected;
    size_t LibResume;               // cursor to restore when a released list is read again
    size_t LibCount;
    bool LibOpen;
    esp_err_t LibError;
    bool ConfirmForget;

    // Playlists
    bool PlLoaded;
    esp_err_t PlError;
    size_t PlCount;
    size_t PlSelected;              // row: 0 = NEW PLAYLIST, then playlists
    size_t PlConfirm;               // row waiting for a second START (SIZE_MAX: none)
    size_t PlOpen;                  // open playlist (index in the list)
    char PlName[64];                // its name (raw)
    size_t SongCount;
    size_t SongSelected;            // row: PLAY ALL, RENAME, then songs
    size_t SongConfirm;

    // Adding a song / folder from MUSIC
    bool AddLoaded;
    esp_err_t AddError;
    size_t AddSelected;             // row: 0 = NEW PLAYLIST, then playlists
    char AddPath[300];
    bool AddFolder;

    // Renaming
    char Name[kMaxNameBuffer];
    size_t NameLength;
    size_t Cursor;

    // MUSIC MODE: lock and screen off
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

    char Toast[64];
    uint32_t ToastUntil;            // 0: none

    bool GameStopped;               // last value given to SetGameStopped

    // MUSIC MODE: LEFT/RIGHT tapped = previous/next song, held = skim
    int SkimDir;                    // -1 / +1 while LEFT / RIGHT is down, 0: not
    uint32_t SkimDownAt, SkimNextAt;
    bool Skimmed;                   // this press skimmed (so it's no tap)

    lv_obj_t *pNames[kVisibleRows];
    lv_obj_t *pValues[kVisibleRows];
    lv_obj_t *pSelection;
    lv_obj_t *pStatus;
    lv_obj_t *pHint;
    bool RowIsName;                 // set by a GetRow function: the row is a name (Unicode font)

    // MUSIC MODE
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

// Text the menu font can show (see OSD_MenuText: curly apostrophes, accents...)
static void Sanitize(const char *pIn, char *pOut, size_t OutSize)
{
    OSD_MenuText(pIn, pOut, OutSize);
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
    char Clean[60];                     // callers' buffers hold 64 (ASCII: no cut characters)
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
    Sanitize(pText, Ctx.Toast, sizeof(Ctx.Toast));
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

    Ctx.pHint = Label(pScreen, kListX, kHintY, kListW);
    SetLongMode(Ctx.pHint, LV_LABEL_LONG_SCROLL_CIRCULAR);

    Ctx.pSelection = lv_obj_create(pScreen);
    lv_obj_remove_style_all(Ctx.pSelection);
    lv_obj_set_size(Ctx.pSelection, kListW + 4, 11);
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

    // MUSIC MODE, on top of the menu (created after it, so drawn over it).
    Ctx.pNpBg = BlackBox(pScreen);
    Ctx.pNpHeader = Label(pScreen, kNpX, 6, 90);
    lv_obj_set_style_text_color(Ctx.pNpHeader, Accent, 0);
    Ctx.pNpBadge = Label(pScreen, kNpX + 90, 6, kNpW - 90);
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
    Ctx.pNpLegend = Label(pScreen, kNpX, 92, kNpW);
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
        char Name[128] = "", Value[32] = "";
        Ctx.RowIsName = false;
        GetRow(Index, Name, sizeof(Name), Value, sizeof(Value), pBt, pMusic);
        const bool IsName = Ctx.RowIsName && !WithValues;
        const bool IsSelected = Index == Selected;
        const lv_color_t Color = lv_color_hex(IsSelected ? 0xffffff : 0x999999);
        const int RowY = kListY + (int)Row * kRowHeight;
        if (IsSelected)
        {
            lv_obj_set_pos(Ctx.pSelection, kListX - 3, RowY - (IsName ? kNameBoxTop : 2));
            lv_obj_set_height(Ctx.pSelection, IsName ? kNameBoxH : 11);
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
        lv_obj_set_width(Ctx.pNames[Row], WithValues ? kNameW : kListW);
        SetLongMode(Ctx.pNames[Row],
            (IsSelected && !WithValues) ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_color(Ctx.pNames[Row], Color, 0);
        SetText(Ctx.pNames[Row], Name);

        if (WithValues)
        {
            lv_obj_clear_flag(Ctx.pValues[Row], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_text_color(Ctx.pValues[Row], Color, 0);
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
    SetText(Ctx.pStatus, pText);
}

// The hint line; a recent toast or the lock countdown takes its place.
// The hint line in the menu font (the normal case) or, for a song title, in
// the name font (3 px higher, it is taller).
static void HintFont(bool Name)
{
    if (Name) lv_obj_set_style_text_font(Ctx.pHint, OSD_GetNameFont(), 0);
    else lv_obj_remove_local_style_prop(Ctx.pHint, LV_STYLE_TEXT_FONT, 0);
    lv_obj_set_y(Ctx.pHint, Name ? kHintY - 3 : kHintY);
}

static void SetHint(const char *pText)
{
    char Clean[96];
    HintFont(false);
    if (Ctx.ComboSince != 0)
    {
        snprintf(Clean, sizeof(Clean), "KEEP HOLDING: %s IN %d", Ctx.Locked ? "UNLOCK" : "LOCK", ComboSecondsLeft());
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
    return Error == ESP_ERR_NOT_FOUND ? "NO SD CARD INSTALLED" :
           Error == ESP_ERR_TIMEOUT ? "SD CARD NOT RESPONDING" :
           Error == ESP_ERR_NO_MEM ? "NOT ENOUGH MEMORY" :
           "COULD NOT READ SD CARD";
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
// Root screen
// ---------------------------------------------------------------------------
static const char *BtPowerText(const AudioUIBtStatus_t *pBt)
{
    switch (pBt->Power)
    {
        case kAudioUI_BtOff:      return "OFF";
        case kAudioUI_BtStarting: return "TURNING ON";
        case kAudioUI_BtOn:       return "ON";
        case kAudioUI_BtStopping: return "TURNING OFF";
    }
    return "";
}

static const char *HeadphonesText(const AudioUIBtStatus_t *pBt)
{
    if (pBt->Power != kAudioUI_BtOn) return pBt->HasSaved ? "SAVED" : "NONE";
    switch (pBt->Link)
    {
        case kAudioUI_LinkConnected:  return "CONNECTED";
        case kAudioUI_LinkConnecting: return "CONNECTING";
        case kAudioUI_LinkScanning:   return "SEARCHING";
        case kAudioUI_LinkIdle:       return pBt->HasSaved ? "WAITING" : "NONE";
    }
    return "";
}

static bool ShuffleOn(void)
{
    return Ctx.B.GetShuffle != NULL && Ctx.B.GetShuffle();
}

static void ToggleShuffle(void)
{
    if (Ctx.B.SetShuffle == NULL) return;
    const bool On = !ShuffleOn();
    Ctx.B.SetShuffle(On);
    Toast(On ? "SHUFFLE ON" : "SHUFFLE OFF");
}

static void GetRootRow(size_t Index, char *pName, size_t NameSize, char *pValue, size_t ValueSize,
                       const AudioUIBtStatus_t *pBt, const AudioUIMusicStatus_t *pMusic)
{
    snprintf(pName, NameSize, "%s", kRowNames[Index]);
    switch ((Row_t)Index)
    {
        case kRow_Bluetooth:
            snprintf(pValue, ValueSize, "%s", BtPowerText(pBt));
            break;
        case kRow_Headphones:
            snprintf(pValue, ValueSize, "%s", HeadphonesText(pBt));
            break;
        case kRow_Devices:
            if (pBt->NumSaved > 0) snprintf(pValue, ValueSize, "%u", (unsigned)pBt->NumSaved);
            break;
        case kRow_PlayPause:
            snprintf(pValue, ValueSize, "%s",
                     pMusic->State == kAudioUI_MusicPlaying ? "PLAYING" :
                     pMusic->State == kAudioUI_MusicPaused ? "PAUSED" : "STOPPED");
            break;
        case kRow_Shuffle:
            snprintf(pValue, ValueSize, "%s", ShuffleOn() ? "ON" : "OFF");
            break;
        case kRow_Sound:
            // What's out of the ordinary.
            if (Ctx.B.GetSpeed != NULL && Ctx.B.GetSpeed() != 100)
                snprintf(pValue, ValueSize, "SPEED %u%%", (unsigned)Ctx.B.GetSpeed());
            else if (Ctx.B.GetEq != NULL && Ctx.B.EqName != NULL && Ctx.B.GetEq() != 0 && Ctx.B.EqName(Ctx.B.GetEq()))
                snprintf(pValue, ValueSize, "%s", Ctx.B.EqName(Ctx.B.GetEq()));
            else if (Ctx.B.GetMono != NULL && Ctx.B.GetMono())
                snprintf(pValue, ValueSize, "MONO");
            break;
        case kRow_GameSound:
            if (Ctx.B.IsSpeakerLinkAvailable == NULL || !Ctx.B.IsSpeakerLinkAvailable())
                snprintf(pValue, ValueSize, "%s", "SPEAKER");
            else
                snprintf(pValue, ValueSize, "%s",
                         Ctx.B.GetGameToHeadphones != NULL && Ctx.B.GetGameToHeadphones() ? "HEADPHONES" : "SPEAKER");
            break;
        case kRow_MuteGame:
            snprintf(pValue, ValueSize, "%s", Ctx.B.GetMuteGame != NULL && Ctx.B.GetMuteGame() ? "ON" : "OFF");
            break;
        case kRow_Aggressive:
            snprintf(pValue, ValueSize, "%s",
                     Ctx.B.GetAggressive != NULL && Ctx.B.GetAggressive() ? "ON" : "OFF");
            break;
        case kRow_Forget:
            snprintf(pValue, ValueSize, "%s", Ctx.ConfirmForget ? "PRESS A AGAIN" : "");
            break;
        case kRow_Memory:
            // "now / lowest since boot", in KB. A refreshes it.
            if (Ctx.B.GetFreeHeap != NULL && Ctx.B.GetMinFreeHeap != NULL)
            {
                snprintf(pValue, ValueSize, "%luK / %luK",
                         (unsigned long)(Ctx.B.GetFreeHeap() / 1024),
                         (unsigned long)(Ctx.B.GetMinFreeHeap() / 1024));
            }
            break;
        default:
            break;
    }
}

static void RootHint(const AudioUIBtStatus_t *pBt, const AudioUIMusicStatus_t *pMusic)
{
    char Text[96];
    if (Ctx.ConfirmForget)
    {
        SetHint(pBt->HasSaved ? pBt->SavedName : "NO HEADPHONES SAVED");
        return;
    }
    if (Ctx.RootSelected == kRow_Headphones && pBt->Power == kAudioUI_BtOn && pBt->HasSaved)
    {
        if (pBt->Link == kAudioUI_LinkIdle)
        {
            SetHint("A: CONNECT NOW (TAKES THEM FROM OTHER DEVICES)");
            return;
        }
        if (pBt->Link == kAudioUI_LinkConnected)
        {
            SetHint("A: DISCONNECT");
            return;
        }
    }
    switch ((Row_t)Ctx.RootSelected)
    {
        case kRow_GameSound:
            if (Ctx.B.IsSpeakerLinkAvailable == NULL || !Ctx.B.IsSpeakerLinkAvailable())
                SetHint("NEEDS THE AUDIO FPGA UPDATE (18.39)");
            else
                SetHint("WHERE GAME SOUND GOES WHILE HEADPHONES ARE CONNECTED");
            return;
        case kRow_ShuffleAll:
            SetHint("EVERY SONG IN EVERY FOLDER, IN RANDOM ORDER");
            return;
        case kRow_Devices:
            SetHint("HEADPHONES, SPEAKERS, CAR: SWITCH OR FORGET");
            return;
        case kRow_PairNew:
            SetHint("ADD HEADPHONES, A SPEAKER OR A CAR STEREO");
            return;
        case kRow_Aggressive:
            if (Ctx.B.GetAggressive == NULL) break;
            SetHint(Ctx.B.GetAggressive() ? "ON: BT ON = TAKE HEADPHONES FROM OTHER DEVICES"
                                           : "OFF: RECONNECT ONLY IF CHROMATIC WAS LAST USED");
            return;
        case kRow_Memory:
            if (Ctx.B.GetLargestFreeBlock == NULL) break;
            snprintf(Text, sizeof(Text), "LARGEST FREE BLOCK %luK",
                     (unsigned long)(Ctx.B.GetLargestFreeBlock() / 1024));
            SetHint(Text);
            return;
        case kRow_Playlists:
            SetHint("MAKE AND PLAY PLAYLISTS");
            return;
        case kRow_MusicMode:
            SetHint("FULL-SCREEN PLAYER WITH SCREEN OFF AND LOCK");
            return;
        case kRow_Shuffle:
            SetHint("PLAY SONGS IN A RANDOM ORDER");
            return;
        case kRow_Sound:
            SetHint("SOUND CHECK, EQUALIZER, MONO, SPEED");
            return;
        case kRow_MuteGame:
            SetHint("ON: NO GAME SOUND WHILE MUSIC PLAYS. IT COMES BACK WHEN YOU PAUSE");
            return;
        case kRow_StopMusic:
            SetHint("ENDS THE MUSIC: GAME SOUND BACK TO NORMAL");
            return;
        default:
            break;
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

static void DrawRoot(const AudioUIBtStatus_t *pBt, const AudioUIMusicStatus_t *pMusic)
{
    ShowList(kNumRows, Ctx.RootSelected, true, GetRootRow, pBt, pMusic);
    RootHint(pBt, pMusic);
}

static void OpenLibraryScreen(void)
{
    Ctx.Screen = kScreen_Library;
    Ctx.LibOpen = false;
}

static void OpenPlaylistsScreen(void)
{
    Ctx.Screen = kScreen_Playlists;
    Ctx.PlLoaded = false;
    Ctx.PlConfirm = SIZE_MAX;
}

static void ShuffleAll(void)
{
    if (Ctx.B.PlayAll == NULL) return;
    size_t Songs = 0;
    const esp_err_t Result = Ctx.B.PlayAll(&Songs);     // reads every folder: a moment
    char Text[64];
    if (Result == ESP_OK)
    {
        GoNowPlaying(Ctx.Screen);
        snprintf(Text, sizeof(Text), "SHUFFLING %u SONGS", (unsigned)Songs);
        Toast(Text);
        return;
    }
    AudioUIMusicStatus_t Music;
    Ctx.B.GetMusicStatus(&Music);
    if (Result == ESP_ERR_NOT_FOUND) Toast("NO SONGS IN THE MUSIC FOLDER");
    else if (Music.Message[0] != '\0') Toast(Music.Message);
    else Toast(SdErrorText(Result));
}

static void RootButton(Button_t Button, const AudioUIBtStatus_t *pBt, const AudioUIMusicStatus_t *pMusic)
{
    if (Button == kButton_Up || Button == kButton_Down)
    {
        Ctx.ConfirmForget = false;
        Ctx.RootSelected = Button == kButton_Up
            ? (Ctx.RootSelected == 0 ? kNumRows - 1 : Ctx.RootSelected - 1)
            : (Ctx.RootSelected + 1) % kNumRows;
        return;
    }
    if (Button == kButton_B)
    {
        Ctx.ConfirmForget = false;
        return;
    }
    if (Button != kButton_A) return;

    const bool On = pBt->Power == kAudioUI_BtOn;
    switch ((Row_t)Ctx.RootSelected)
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

        case kRow_Music:
            OpenLibraryScreen();
            break;

        case kRow_ShuffleAll:
            ShuffleAll();
            break;

        case kRow_Playlists:
            OpenPlaylistsScreen();
            break;

        case kRow_MusicMode:
            GoNowPlaying(kScreen_Root);
            break;

        case kRow_PlayPause:
            if (pMusic->State == kAudioUI_MusicStopped) OpenLibraryScreen();
            else Ctx.B.TogglePause();
            break;

        case kRow_Next:
            Ctx.B.Next();
            break;

        case kRow_StopMusic:
            if (pMusic->State != kAudioUI_MusicStopped)
            {
                Ctx.B.Stop();
                Toast("MUSIC STOPPED");
            }
            break;

        case kRow_Shuffle:
            ToggleShuffle();
            break;

        case kRow_Sound:
            if (Ctx.B.GetSoundCheck == NULL) break;
            Ctx.Screen = kScreen_Sound;
            Ctx.SoundSelected = 0;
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

        case kRow_Forget:
            if (Ctx.ConfirmForget)
            {
                Ctx.B.ForgetSaved();
                Ctx.ConfirmForget = false;
            }
            else if (pBt->HasSaved) Ctx.ConfirmForget = true;
            break;

        default:
            break;
    }
}

// ---------------------------------------------------------------------------
// SOUND screen
// ---------------------------------------------------------------------------
enum { kSnd_Check, kSnd_Eq, kSnd_Mono, kSnd_Speed, kSnd_Count };

static void GetSoundRow(size_t Index, char *pName, size_t NameSize, char *pValue, size_t ValueSize,
                        const AudioUIBtStatus_t *pBt, const AudioUIMusicStatus_t *pMusic)
{
    (void)pBt; (void)pMusic;
    static const char *const kNames[kSnd_Count] = {"SOUND CHECK", "EQUALIZER", "MONO", "SPEED"};
    snprintf(pName, NameSize, "%s", kNames[Index]);
    switch (Index)
    {
        case kSnd_Check:
        {
            const char *pMode = Ctx.B.SoundCheckName(Ctx.B.GetSoundCheck());
            snprintf(pValue, ValueSize, "%s", pMode != NULL ? pMode : "?");
        }
            break;
        case kSnd_Eq:
        {
            const char *pEq = Ctx.B.EqName(Ctx.B.GetEq());
            snprintf(pValue, ValueSize, "%s", pEq != NULL ? pEq : "?");
            break;
        }
        case kSnd_Mono:
            snprintf(pValue, ValueSize, "%s", Ctx.B.GetMono() ? "ON" : "OFF");
            break;
        case kSnd_Speed:
        {
            const unsigned s = Ctx.B.GetSpeed();
            snprintf(pValue, ValueSize, "%u.%02uX", s / 100, s % 100);
            break;
        }
        default:
            break;
    }
}

static void DrawSound(void)
{
    if (Ctx.SoundSelected >= kSnd_Count) Ctx.SoundSelected = 0;
    ShowList(kSnd_Count, Ctx.SoundSelected, true, GetSoundRow, NULL, NULL);
    switch (Ctx.SoundSelected)
    {
        case kSnd_Check: SetHint("SONGS (AND GAME SOUND ON BLUETOOTH) AT ONE LOUDNESS. LEFT/RIGHT: CHANGE"); break;
        case kSnd_Eq:    SetHint("LEFT/RIGHT: OFF, BASS, TREBLE, VOCAL, BASS+TREBLE"); break;
        case kSnd_Mono:  SetHint("THE SAME SOUND IN BOTH EARS. A: ON/OFF"); break;
        case kSnd_Speed: SetHint("TAPE STYLE: FASTER SOUNDS HIGHER. LEFT/RIGHT: CHANGE  A: NORMAL"); break;
        default: break;
    }
}

static void SoundButton(Button_t Button)
{
    if (Button == kButton_B)
    {
        Ctx.Screen = kScreen_Root;
        Ctx.RootSelected = kRow_Sound;
        return;
    }
    if (Button == kButton_Up || Button == kButton_Down)
    {
        Ctx.SoundSelected = Button == kButton_Up ? (Ctx.SoundSelected == 0 ? kSnd_Count - 1 : Ctx.SoundSelected - 1)
                                                 : (Ctx.SoundSelected + 1) % kSnd_Count;
        return;
    }
    const bool Left = Button == kButton_Left, Right = Button == kButton_Right, A = Button == kButton_A;
    if (!Left && !Right && !A) return;
    switch (Ctx.SoundSelected)
    {
        case kSnd_Check:
        {
            int Count = 0;
            while (Ctx.B.SoundCheckName(Count) != NULL) ++Count;
            if (Count == 0) break;
            const int Mode = Ctx.B.GetSoundCheck();
            Ctx.B.SetSoundCheck(Left ? (Mode + Count - 1) % Count : (Mode + 1) % Count);
            break;
        }
        case kSnd_Mono:
            Ctx.B.SetMono(!Ctx.B.GetMono());
            break;
        case kSnd_Eq:
        {
            int Count = 0;
            while (Ctx.B.EqName(Count) != NULL) ++Count;
            if (Count == 0) break;
            const int Eq = Ctx.B.GetEq();
            Ctx.B.SetEq(Left ? (Eq + Count - 1) % Count : (Eq + 1) % Count);
            break;
        }
        case kSnd_Speed:
        {
            const unsigned s = Ctx.B.GetSpeed();
            Ctx.B.SetSpeed((uint16_t)(A ? 100 : Left ? (s > 75 ? s - 5 : 75) : (s < 150 ? s + 5 : 150)));
            break;
        }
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
        SetHint(Searching ? "SEARCHING...  A: PAIR" : "A: PAIR   B: BACK");
        return;
    }
    if (pBt->Power == kAudioUI_BtOff || pBt->Power == kAudioUI_BtStopping)
    {
        ShowMessage(pBt->Message[0] ? pBt->Message : "BLUETOOTH IS OFF");
        SetHint("A: TRY AGAIN   B: BACK");
        return;
    }
    if (Searching)
    {
        ShowMessage("SEARCHING...\n\nPUT AIRPODS IN THE CASE,\nOPEN THE LID, AND HOLD\nTHE BUTTON ON THE BACK");
        SetHint("UNTIL THE LIGHT FLASHES WHITE");
        return;
    }
    ShowMessage("NO HEADPHONES FOUND");
    SetHint("A: SEARCH AGAIN   B: BACK");
}

static void ScanButton(Button_t Button, const AudioUIBtStatus_t *pBt)
{
    if (Button == kButton_B)
    {
        Ctx.Screen = kScreen_Root;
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
            Ctx.Screen = kScreen_Root;
            Ctx.RootSelected = kRow_Headphones;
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
        ShowMessage("NO SAVED DEVICES\n\nUSE PAIR NEW TO ADD\nHEADPHONES, A SPEAKER\nOR A CAR STEREO");
        SetHint("B: BACK");
        return;
    }
    if (Ctx.DevSelected >= pBt->NumSaved) Ctx.DevSelected = pBt->NumSaved - 1;
    // Full names (no value column); the selected one's state is in the hint.
    ShowList(pBt->NumSaved, Ctx.DevSelected, false, GetDeviceRow, pBt, NULL);
    const bool Current = Ctx.DevSelected == 0 && pBt->Power == kAudioUI_BtOn;
    if (Ctx.DevConfirm != SIZE_MAX) SetHint("START AGAIN: FORGET IT   B: KEEP IT");
    else if (Current && pBt->Link == kAudioUI_LinkConnected) SetHint("CONNECTED   START: FORGET   B: BACK");
    else if (Current && pBt->Link == kAudioUI_LinkConnecting) SetHint("CONNECTING...   START: FORGET");
    else SetHint("A: CONNECT   START: FORGET   B: BACK");
}

static void DevicesButton(Button_t Button, const AudioUIBtStatus_t *pBt)
{
    const size_t Count = pBt->NumSaved;
    if (Button == kButton_B)
    {
        if (Ctx.DevConfirm != SIZE_MAX) Ctx.DevConfirm = SIZE_MAX;
        else
        {
            Ctx.Screen = kScreen_Root;
            Ctx.RootSelected = kRow_Devices;
        }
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
        char Name[kAudioUI_NameLength + 16];
        if (Ctx.B.GetSavedName != NULL) (void)Ctx.B.GetSavedName((uint8_t)Ctx.DevSelected, Raw);
        Ctx.B.ConnectSavedAt((uint8_t)Ctx.DevSelected);     // turns Bluetooth on if needed
        char Clean[kAudioUI_NameLength];
        Sanitize(Raw, Clean, sizeof(Clean));            // the hint line uses the menu font
        snprintf(Name, sizeof(Name), "CONNECTING: %s", Clean);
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
        Toast("DEVICE FORGOTTEN");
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
        char Text[96];
        const int Errno = Ctx.B.GetLibraryErrno != NULL ? Ctx.B.GetLibraryErrno() : 0;
        snprintf(Text, sizeof(Text), "%s\n\n%s\nERRNO %d", SdErrorText(Ctx.LibError),
                 esp_err_to_name(Ctx.LibError), Errno);
        ShowMessage(Text);      // e.g. "COULD NOT READ SD CARD / ESP_ERR_NO_MEM / ERRNO 0"
        SetHint("A: RETRY   B: BACK");
        return;
    }
    if (Ctx.LibCount == 0)
    {
        ShowMessage(Ctx.B.AtRoot() ? "NO MUSIC YET\n\nPUT MP3 FILES IN A\nFOLDER CALLED MUSIC\nON THE SD CARD" : "EMPTY FOLDER");
        SetHint("A: REFRESH   B: BACK");
        return;
    }
    ShowList(Ctx.LibCount, Ctx.LibSelected, false, GetLibRow, NULL, pMusic);

    char Text[96];
    if (pMusic->Message[0] != '\0') SetHint(pMusic->Message);
    else
    {
        snprintf(Text, sizeof(Text), "%u/%u  A: %s  START: ADD TO PLAYLIST",
                 (unsigned)(Ctx.LibSelected + 1), (unsigned)Ctx.LibCount,
                 Ctx.B.IsDirectory(Ctx.LibSelected) ? "OPEN" : "PLAY");
        SetHint(Text);
    }
}

static void LeaveLibrary(void)
{
    Ctx.B.CloseLibrary();
    Ctx.LibOpen = false;
    Ctx.Screen = kScreen_Root;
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

// START on a song or folder: choose a playlist for it.
static void LibraryStart(void)
{
    if (Ctx.LibError != ESP_OK || Ctx.LibCount == 0 || Ctx.B.CatalogDir == NULL) return;
    const char *pName = Ctx.B.NameAt(Ctx.LibSelected);
    if (pName == NULL) return;
    const int n = snprintf(Ctx.AddPath, sizeof(Ctx.AddPath), "%s/%s", Ctx.B.CatalogDir(), pName);
    if (n <= 0 || (size_t)n >= sizeof(Ctx.AddPath))
    {
        Toast("NAME TOO LONG");
        return;
    }
    Ctx.AddFolder = Ctx.B.IsDirectory(Ctx.LibSelected);
    Ctx.AddLoaded = false;
    Ctx.AddSelected = 0;
    Ctx.Screen = kScreen_AddTo;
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
        snprintf(pName, NameSize, "%s", "+ NEW PLAYLIST");
        return;
    }
    Sanitize(Ctx.B.PlaylistName(Index - 1), pName, NameSize);
    const bool Confirm = Ctx.Screen == kScreen_Playlists && Ctx.PlConfirm == Index;
    if (Confirm) snprintf(pValue, ValueSize, "%s", "DELETE?");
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
        SetHint("A: RETRY   B: BACK");
        return;
    }
    ShowList(Ctx.PlCount + 1, Ctx.PlSelected, true, GetPlaylistRow, NULL, NULL);
    if (Ctx.PlConfirm != SIZE_MAX) SetHint("START AGAIN: DELETE IT   B: KEEP IT");
    else if (Ctx.PlSelected == 0)
        SetHint(Ctx.PlCount == 0 ? "NO PLAYLISTS YET. A: MAKE ONE" : "A: MAKE A NEW PLAYLIST");
    else SetHint("A: OPEN   START: DELETE");
}

static void PlaylistsButton(Button_t Button)
{
    if (Ctx.PlError != ESP_OK)
    {
        if (Button == kButton_A) Ctx.PlLoaded = false;
        else if (Button == kButton_B) { Ctx.B.ReleasePlaylists(); Ctx.Screen = kScreen_Root; }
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
                else Toast(Result == ESP_ERR_NO_MEM ? "TOO MANY PLAYLISTS" : "COULD NOT MAKE A PLAYLIST");
            }
            else OpenPlaylistView(Ctx.PlSelected - 1);
            break;
        case kButton_B:
            if (Ctx.PlConfirm != SIZE_MAX) Ctx.PlConfirm = SIZE_MAX;
            else
            {
                Ctx.B.ReleasePlaylists();
                Ctx.Screen = kScreen_Root;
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
    char Text[96];
    snprintf(Text, sizeof(Text), Result == ESP_OK ? "DELETED %s" : "COULD NOT DELETE %s", Name);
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
        SetHint("A: RETRY   B: BACK");
        return;
    }
    ShowList(Ctx.PlCount + 1, Ctx.AddSelected, true, GetPlaylistRow, NULL, NULL);
    char What[64], Text[128];
    SanitizeTitle(Ctx.AddPath, Ctx.AddFolder, What, sizeof(What));
    snprintf(Text, sizeof(Text), "ADD %s%s TO...  A: ADD  B: CANCEL", Ctx.AddFolder ? "FOLDER " : "", What);
    SetHint(Text);
}

static void AddToButton(Button_t Button)
{
    if (Button == kButton_B)
    {
        Ctx.Screen = kScreen_Library;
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
            Toast(Made == ESP_ERR_NO_MEM ? "TOO MANY PLAYLISTS" : "COULD NOT MAKE A PLAYLIST");
            return;
        }
    }
    char Name[48];
    Sanitize(Ctx.B.PlaylistName(Index), Name, sizeof(Name));
    size_t Added = 0;
    const esp_err_t Result = Ctx.B.AddToPlaylist(Index, Ctx.AddPath, Ctx.AddFolder, &Added);
    char Text[96];
    if (Result == ESP_OK && Added > 0)
        snprintf(Text, sizeof(Text), "ADDED %u SONG%s TO %s", (unsigned)Added, Added == 1 ? "" : "S", Name);
    else if (Result == ESP_OK)
        snprintf(Text, sizeof(Text), Ctx.AddFolder ? "NO NEW SONGS FOR %s" : "ALREADY IN %s", Name);
    else if (Result == ESP_ERR_NO_MEM)
        snprintf(Text, sizeof(Text), "%s IS FULL", Name);
    else
        snprintf(Text, sizeof(Text), "COULD NOT SAVE %s", Name);
    Toast(Text);
    Ctx.AddLoaded = false;
    Ctx.Screen = kScreen_Library;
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
        snprintf(pName, NameSize, "PLAY ALL (%u)%s", (unsigned)Ctx.SongCount, ShuffleOn() ? " SHUFFLED" : "");
        return;
    }
    if (Index == kPlRow_Rename)
    {
        snprintf(pName, NameSize, "%s", "RENAME");
        return;
    }
    char Title[112];
    const size_t Song = Index - kPlRow_FirstSong;
    NameTitle(Ctx.B.PlaylistSongAt(Song), Ctx.B.PlaylistSongTitle != NULL ? Ctx.B.PlaylistSongTitle(Song) : NULL,
              false, Title, sizeof(Title));
    if (Ctx.SongConfirm == Index) snprintf(pName, NameSize, "REMOVE? %s", Title);
    else snprintf(pName, NameSize, "%s", Title);
}

static void DrawPlaylist(void)
{
    ShowList(Ctx.SongCount + kPlRow_FirstSong, Ctx.SongSelected, false, GetSongRow, NULL, NULL);
    char Name[64], Text[128];
    Sanitize(Ctx.PlName, Name, sizeof(Name));
    if (Ctx.SongConfirm != SIZE_MAX) SetHint("START AGAIN: REMOVE IT   B: KEEP IT");
    else if (Ctx.SongSelected == kPlRow_Rename) SetHint("A: GIVE IT A NEW NAME");
    else if (Ctx.SongSelected == kPlRow_PlayAll)
    {
        if (Ctx.SongCount == 0) snprintf(Text, sizeof(Text), "%s IS EMPTY: ADD SONGS IN MUSIC WITH START", Name);
        else snprintf(Text, sizeof(Text), "%s  A: PLAY", Name);
        SetHint(Text);
    }
    else SetHint("A: PLAY FROM HERE   START: REMOVE");
}

static void PlayFromPlaylist(size_t Song)
{
    if (Ctx.SongCount == 0)
    {
        Toast("THE PLAYLIST IS EMPTY");
        return;
    }
    if (Ctx.B.PlayPlaylist(Song) == ESP_OK)
    {
        GoNowPlaying(kScreen_Playlist);
        return;
    }
    AudioUIMusicStatus_t Music;
    Ctx.B.GetMusicStatus(&Music);
    Toast(Music.Message[0] != '\0' ? Music.Message : "COULD NOT PLAY THE PLAYLIST");
}

static void StartRename(void)
{
    char Clean[64];
    Sanitize(Ctx.PlName, Clean, sizeof(Clean));
    size_t Max = Ctx.B.MaxPlaylistName;
    if (Max == 0 || Max >= kMaxNameBuffer) Max = kMaxNameBuffer - 1;
    size_t n = 0;
    for (const char *p = Clean; *p && n < Max; ++p)
        Ctx.Name[n++] = strchr(kNameChars, *p) != NULL ? *p : ' ';
    Ctx.Name[n] = '\0';
    Ctx.NameLength = n;
    Ctx.Cursor = n < Max ? n : Max - 1;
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
            if (Ctx.SongSelected == kPlRow_PlayAll) PlayFromPlaylist(AUDIO_UI_START_ANY);
            else if (Ctx.SongSelected == kPlRow_Rename) StartRename();
            else PlayFromPlaylist(Ctx.SongSelected - kPlRow_FirstSong);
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
        Toast("COULD NOT SAVE THE PLAYLIST");
        return;
    }
    --Ctx.SongCount;
    if (Ctx.SongSelected >= Ctx.SongCount + kPlRow_FirstSong) Ctx.SongSelected = Ctx.SongCount + kPlRow_FirstSong - 1;
    Toast("REMOVED");
}

// ---------------------------------------------------------------------------
// Renaming a playlist
// ---------------------------------------------------------------------------
static size_t MaxName(void)
{
    const size_t Max = Ctx.B.MaxPlaylistName;
    return Max == 0 || Max >= kMaxNameBuffer ? kMaxNameBuffer - 1 : Max;
}

static void DrawRename(void)
{
    // The letter being changed is shown in brackets: "JOG [M]IX".
    char Text[128];
    size_t n = (size_t)snprintf(Text, sizeof(Text), "%s", "NEW NAME:\n\n");
    for (size_t k = 0; k <= Ctx.NameLength && n + 4 < sizeof(Text); ++k)
    {
        const char c = k < Ctx.NameLength ? Ctx.Name[k] : '_';
        if (k == Ctx.Cursor)
        {
            Text[n++] = '[';
            Text[n++] = c == ' ' ? '_' : c;
            Text[n++] = ']';
        }
        else if (k < Ctx.NameLength)
        {
            Text[n++] = c;
        }
    }
    Text[n] = '\0';
    ShowMessage(Text);
    SetHint("UP/DOWN: LETTER  LEFT/RIGHT: MOVE  START: ERASE  A: SAVE  B: CANCEL");
}

static void RenameButton(Button_t Button)
{
    const size_t Max = MaxName();
    switch (Button)
    {
        case kButton_Up:
        case kButton_Down:
        {
            const size_t NumChars = sizeof(kNameChars) - 1;
            size_t Index = 0;
            if (Ctx.Cursor < Ctx.NameLength)
            {
                const char *p = strchr(kNameChars, Ctx.Name[Ctx.Cursor]);
                Index = p != NULL ? (size_t)(p - kNameChars) : 0;
                Index = Button == kButton_Up ? (Index + 1) % NumChars : (Index + NumChars - 1) % NumChars;
            }
            else
            {
                if (Ctx.NameLength >= Max) break;
                Index = Button == kButton_Up ? 1 : NumChars - 1;    // start at A (or the last symbol)
                Ctx.NameLength = Ctx.Cursor + 1;
                Ctx.Name[Ctx.NameLength] = '\0';
            }
            Ctx.Name[Ctx.Cursor] = kNameChars[Index];
            break;
        }
        case kButton_Left:
            if (Ctx.Cursor > 0) --Ctx.Cursor;
            break;
        case kButton_Right:
            if (Ctx.Cursor < Ctx.NameLength && Ctx.Cursor + 1 < Max) ++Ctx.Cursor;
            break;
        case kButton_B:
            Ctx.Screen = kScreen_Playlist;
            break;
        case kButton_A:
        {
            size_t NewIndex = Ctx.PlOpen;
            const esp_err_t Result = Ctx.B.RenamePlaylist(Ctx.PlOpen, Ctx.Name, &NewIndex);
            if (Result == ESP_ERR_INVALID_STATE) { Toast("THAT NAME IS ALREADY USED"); break; }
            if (Result == ESP_ERR_INVALID_ARG) { Toast("TYPE A NAME FIRST"); break; }
            if (Result != ESP_OK) Toast("COULD NOT RENAME IT");
            // Renaming rereads the list (closing the playlist): open it again.
            OpenPlaylistView(NewIndex);
            Ctx.SongSelected = kPlRow_Rename;
            if (Result == ESP_OK) Toast("RENAMED");
            break;
        }
        default:
            break;
    }
}

static void RenameStart(void)
{
    // Erase the letter at the cursor (or the one before it at the end).
    if (Ctx.Cursor < Ctx.NameLength)
    {
        memmove(&Ctx.Name[Ctx.Cursor], &Ctx.Name[Ctx.Cursor + 1], Ctx.NameLength - Ctx.Cursor);
        --Ctx.NameLength;
    }
    else if (Ctx.NameLength > 0)
    {
        Ctx.Name[--Ctx.NameLength] = '\0';
        Ctx.Cursor = Ctx.NameLength;
    }
}

// ---------------------------------------------------------------------------
// MUSIC MODE (full screen)
// ---------------------------------------------------------------------------
static void DrawNowPlaying(const AudioUIMusicStatus_t *pMusic)
{
    char Text[200], Clean[96];
    const bool Stopped = pMusic->State == kAudioUI_MusicStopped;

    SetText(Ctx.pNpHeader, "MUSIC MODE");
    SetText(Ctx.pNpBadge, Ctx.Locked ? "LOCKED" : "");

    // Title, then artist, album and source, each line only if there is one.
    lv_obj_t *Lines[] = {Ctx.pNpArtist, Ctx.pNpAlbum, Ctx.pNpSource};
    size_t Used = 0;
    if (Stopped) SetText(Ctx.pNpTitle, "NOTHING PLAYING");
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
            OSD_NameText(pMusic->Source, Clean, sizeof(Clean), true);
            snprintf(Text, sizeof(Text), "FROM %s", Clean);
            SetText(Lines[Used++], Text);
        }
    }
    while (Used < ARRAY_SIZE(Lines)) SetText(Lines[Used++], "");

    // State line: what's happening, or the last message / toast.
    if (Ctx.ToastUntil != 0) snprintf(Text, sizeof(Text), "%s", Ctx.Toast);
    else if (pMusic->Message[0] != '\0' && pMusic->State != kAudioUI_MusicPlaying)
        Sanitize(pMusic->Message, Text, sizeof(Text));
    else if (Stopped) snprintf(Text, sizeof(Text), "%s", "STOPPED");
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
                 pMusic->State == kAudioUI_MusicPlaying ? "> PLAYING" : "|| PAUSED", Time,
                 (unsigned)pMusic->Track, (unsigned)pMusic->TrackCount);
    }
    SetText(Ctx.pNpState, Text);

    const AudioUIOutput_t Out = Ctx.B.GetOutput != NULL ? Ctx.B.GetOutput() : kAudioUI_OutputNone;
    snprintf(Text, sizeof(Text), "SHUFFLE %s   %s", pMusic->Shuffle ? "ON" : "OFF",
             Out == kAudioUI_OutputHeadphones ? "HEADPHONES" : Out == kAudioUI_OutputSpeaker ? "SPEAKER" : "");
    SetText(Ctx.pNpInfo, Text);

    char Last[64];
    if (Ctx.ComboSince != 0)
        snprintf(Last, sizeof(Last), "KEEP HOLDING: %s IN %d", Ctx.Locked ? "UNLOCK" : "LOCK", ComboSecondsLeft());
    else
        snprintf(Last, sizeof(Last), "HOLD SELECT+START 3 SEC: %s", Ctx.Locked ? "UNLOCK" : "LOCK");
    if (Ctx.Locked)
        snprintf(Text, sizeof(Text), "BUTTONS ARE LOCKED\nTHE VOLUME WHEEL STILL WORKS\nSELECT: SCREEN OFF\n%s", Last);
    else if (Stopped)
        snprintf(Text, sizeof(Text), "A: PICK MUSIC   B: BACK\nSTART: SHUFFLE ON/OFF\n\n%s", Last);
    else
        snprintf(Text, sizeof(Text), "A: PLAY/PAUSE   DOWN: STOP\nLEFT/RIGHT: SONG   HOLD: SKIM\n"
                                     "START: SHUFFLE   B: BACK   SELECT: SCREEN OFF\n%s", Last);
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
        case kButton_Down:
            if (pMusic->State != kAudioUI_MusicStopped)
            {
                Ctx.B.Stop();
                Toast("MUSIC STOPPED");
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
        Ctx.ConfirmForget = false;
        if (Ctx.Screen != kScreen_NowPlaying) GoNowPlaying(Ctx.Screen);
        Toast("LOCKED");
    }
    else
    {
        SetScreenOff(false);
        Toast("UNLOCKED");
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
        case kScreen_Root:      GoNowPlaying(kScreen_Root); break;
        case kScreen_Devices:   DevicesStart(); break;
        case kScreen_Library:   LibraryStart(); break;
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
}

// Held LEFT/RIGHT in MUSIC MODE skims: 10 seconds a step, 30 after holding a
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
    Toast(Ctx.SkimDir > 0 ? ">> SKIMMING" : "<< SKIMMING");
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
static bool NeedsLoading(void)
{
    return (Ctx.Screen == kScreen_Library && !Ctx.LibOpen) ||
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
        ShowMessage("AUDIO NOT AVAILABLE");
        return kOSD_Result_Ok;
    }

    WatchMenu();
    HandleStartSelect();
    HandleSkim();

    // The game waits while MUSIC MODE is on screen, and while locked.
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
        case kScreen_Root:       DrawRoot(&Bt, &Music); break;
        case kScreen_Scan:       DrawScan(&Bt); break;
        case kScreen_Devices:    DrawDevices(&Bt); break;
        case kScreen_Library:    DrawLibrary(&Music); break;
        case kScreen_AddTo:      DrawAddTo(); break;
        case kScreen_Playlists:  DrawPlaylists(); break;
        case kScreen_Playlist:   DrawPlaylist(); break;
        case kScreen_Rename:     DrawRename(); break;
        case kScreen_NowPlaying: DrawNowPlaying(&Music); break;
        case kScreen_Sound:      DrawSound(); break;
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

    AudioUIBtStatus_t Bt;
    AudioUIMusicStatus_t Music;
    Ctx.B.GetBtStatus(&Bt);
    Ctx.B.GetMusicStatus(&Music);

    switch (Ctx.Screen)
    {
        case kScreen_Root:       RootButton(Button, &Bt, &Music); break;
        case kScreen_Scan:       ScanButton(Button, &Bt); break;
        case kScreen_Devices:    DevicesButton(Button, &Bt); break;
        case kScreen_Library:    LibraryButton(Button); break;
        case kScreen_AddTo:      AddToButton(Button); break;
        case kScreen_Playlists:  PlaylistsButton(Button); break;
        case kScreen_Playlist:   PlaylistButton(Button); break;
        case kScreen_Rename:     RenameButton(Button); break;
        case kScreen_NowPlaying: NowPlayingButton(Button, &Music); break;
        case kScreen_Sound:      SoundButton(Button); break;
    }
    return kOSD_Result_Ok;
}

uint16_t AudioUI_ClaimedButtons(void)
{
    if (Ctx.Locked || Ctx.ScreenOff || Ctx.Screen == kScreen_NowPlaying || Ctx.Screen == kScreen_Rename ||
        Ctx.Screen == kScreen_Sound)
        return (uint16_t)((1u << kButton_Left) | (1u << kButton_Right));
    return 0;
}

OSD_Result_t AudioUI_OnTransition(void *pArg)
{
    (void)pArg;
    if (Ctx.HaveBackend)
    {
        if (Ctx.LibOpen) Ctx.B.CloseLibrary();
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
    Ctx.ConfirmForget = false;
    Ctx.ComboSince = 0;
    Ctx.ToastUntil = 0;
    Ctx.RenderValid = false;
    DeleteObjects();
    return kOSD_Result_Ok;
}
