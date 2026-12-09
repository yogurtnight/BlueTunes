#include "audio_ui.h"

#include "lvgl.h"
#include "tab_shared.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

// Layout matches the BACKUPS tab (rom_browser_ui.c).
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
};

typedef enum {
    kScreen_Root,
    kScreen_Scan,
    kScreen_Library,
} Screen_t;

typedef enum {
    kRow_Bluetooth,
    kRow_Headphones,
    kRow_PairNew,
    kRow_Music,
    kRow_PlayPause,
    kRow_Next,
    kRow_Volume,
    kRow_GameSound,
    kRow_Aggressive,
    kRow_Forget,
    kRow_Memory,
    kNumRows,
} Row_t;

static const char *const kRowNames[kNumRows] = {
    [kRow_Bluetooth]  = "BLUETOOTH",
    [kRow_Headphones] = "HEADPHONES",
    [kRow_PairNew]    = "PAIR NEW",
    [kRow_Music]      = "MUSIC",
    [kRow_PlayPause]  = "PLAY/PAUSE",
    [kRow_Next]       = "NEXT TRACK",
    [kRow_Volume]     = "MUSIC VOL",
    [kRow_GameSound]  = "GAME SOUND",
    [kRow_Aggressive] = "AGGRESSIVE",
    [kRow_Forget]     = "FORGET",
    [kRow_Memory]     = "FREE RAM",
};

typedef struct {
    AudioUIBackend_t B;
    bool HaveBackend;

    Screen_t Screen;
    size_t RootSelected;
    size_t ScanSelected;
    size_t LibSelected;
    size_t LibCount;
    bool LibOpen;
    esp_err_t LibError;
    bool EditingVolume;
    bool ConfirmForget;

    lv_obj_t *pNames[kVisibleRows];
    lv_obj_t *pValues[kVisibleRows];
    lv_obj_t *pSelection;
    lv_obj_t *pStatus;
    lv_obj_t *pHint;

    bool RenderValid;
    uint32_t SeenBtGen;
    uint32_t SeenMusicGen;
} AudioUIContext_t;

static AudioUIContext_t Ctx;

void AudioUI_RegisterBackend(const AudioUIBackend_t *pBackend)
{
    if (pBackend == NULL) return;
    Ctx.B = *pBackend;
    Ctx.HaveBackend = true;
}

// ---------------------------------------------------------------------------
// Text helpers
// ---------------------------------------------------------------------------

// Upper-case ASCII for the menu font; anything else (accents, emoji, ...)
// becomes a single '?' per character; '_' becomes a space.
static void Sanitize(const char *pIn, char *pOut, size_t OutSize)
{
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)pIn; p != NULL && *p && n + 1 < OutSize; ++p)
    {
        unsigned char c = *p;
        if (c >= 0x80)
        {
            if ((c & 0xC0) == 0x80) continue;       // UTF-8 continuation byte
            c = '?';
        }
        else if (c >= 'a' && c <= 'z') c = (unsigned char)(c - ('a' - 'A'));
        else if (c == '_' || c < ' ') c = ' ';
        pOut[n++] = (char)c;
    }
    pOut[n] = '\0';
}

static void SanitizeTitle(const char *pName, bool Directory, char *pOut, size_t OutSize)
{
    char Temp[96];
    snprintf(Temp, sizeof(Temp), "%s", pName != NULL ? pName : "");
    if (!Directory)
    {
        char *pDot = strrchr(Temp, '.');
        if (pDot != NULL) *pDot = '\0';
    }
    char Clean[96];
    Sanitize(Temp, Clean, sizeof(Clean));
    if (Directory) snprintf(pOut, OutSize, "[%s]", Clean);
    else snprintf(pOut, OutSize, "%s", Clean);
}

// ---------------------------------------------------------------------------
// Objects
// ---------------------------------------------------------------------------
static lv_obj_t *Label(lv_obj_t *pScreen, int X, int Y, int Width)
{
    lv_obj_t *pLabel = lv_label_create(pScreen);
    lv_obj_add_style(pLabel, OSD_GetStyleTextWhite(), 0);
    lv_obj_set_pos(pLabel, X, Y);
    lv_obj_set_width(pLabel, Width);
    return pLabel;
}

static void CreateObjects(lv_obj_t *pScreen, lv_color_t Accent)
{
    Ctx.pStatus = Label(pScreen, kListX, kListY, kListW);
    lv_label_set_long_mode(Ctx.pStatus, LV_LABEL_LONG_WRAP);

    Ctx.pHint = Label(pScreen, kListX, kHintY, kListW);
    lv_label_set_long_mode(Ctx.pHint, LV_LABEL_LONG_SCROLL_CIRCULAR);

    Ctx.pSelection = lv_obj_create(pScreen);
    lv_obj_remove_style_all(Ctx.pSelection);
    lv_obj_set_size(Ctx.pSelection, kListW + 4, 11);
    lv_obj_set_style_border_color(Ctx.pSelection, Accent, 0);
    lv_obj_set_style_border_width(Ctx.pSelection, 1, 0);

    for (size_t Row = 0; Row < kVisibleRows; ++Row)
    {
        Ctx.pNames[Row] = Label(pScreen, kListX, kListY + Row * kRowHeight, kListW);
        lv_obj_set_height(Ctx.pNames[Row], kRowHeight - 2);
        lv_label_set_long_mode(Ctx.pNames[Row], LV_LABEL_LONG_DOT);

        Ctx.pValues[Row] = Label(pScreen, kValueX, kListY + Row * kRowHeight, kValueW);
        lv_obj_set_height(Ctx.pValues[Row], kRowHeight - 2);
        lv_label_set_long_mode(Ctx.pValues[Row], LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(Ctx.pValues[Row], LV_TEXT_ALIGN_RIGHT, 0);
    }
}

static void DeleteObjects(void)
{
    lv_obj_t **Singles[] = {&Ctx.pStatus, &Ctx.pHint, &Ctx.pSelection};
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
        char Name[96] = "", Value[32] = "";
        GetRow(Index, Name, sizeof(Name), Value, sizeof(Value), pBt, pMusic);
        const bool IsSelected = Index == Selected;
        const lv_color_t Color = lv_color_hex(IsSelected ? 0xffffff : 0x999999);

        lv_obj_clear_flag(Ctx.pNames[Row], LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_width(Ctx.pNames[Row], WithValues ? kNameW : kListW);
        lv_label_set_long_mode(Ctx.pNames[Row],
            (IsSelected && !WithValues) ? LV_LABEL_LONG_SCROLL_CIRCULAR : LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_color(Ctx.pNames[Row], Color, 0);
        lv_label_set_text(Ctx.pNames[Row], Name);

        if (WithValues)
        {
            lv_obj_clear_flag(Ctx.pValues[Row], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_text_color(Ctx.pValues[Row], Color, 0);
            lv_label_set_text(Ctx.pValues[Row], Value);
        }
        else
        {
            lv_obj_add_flag(Ctx.pValues[Row], LV_OBJ_FLAG_HIDDEN);
        }

        if (IsSelected) lv_obj_set_pos(Ctx.pSelection, kListX - 3, kListY - 2 + Row * kRowHeight);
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
    lv_label_set_text(Ctx.pStatus, pText);
}

static void SetHint(const char *pText)
{
    char Clean[96];
    Sanitize(pText, Clean, sizeof(Clean));
    lv_label_set_text(Ctx.pHint, Clean);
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
        case kRow_PlayPause:
            snprintf(pValue, ValueSize, "%s",
                     pMusic->State == kAudioUI_MusicPlaying ? "PLAYING" :
                     pMusic->State == kAudioUI_MusicPaused ? "PAUSED" : "STOPPED");
            break;
        case kRow_Volume:
        {
            const unsigned V = Ctx.B.GetVolume != NULL ? Ctx.B.GetVolume() : 0;
            if (Ctx.EditingVolume) snprintf(pValue, ValueSize, "< %u/%u >", V, Ctx.B.MaxVolume);
            else snprintf(pValue, ValueSize, "%u/%u", V, Ctx.B.MaxVolume);
            break;
        }
        case kRow_GameSound:
            if (Ctx.B.IsSpeakerLinkAvailable == NULL || !Ctx.B.IsSpeakerLinkAvailable())
                snprintf(pValue, ValueSize, "%s", "SPEAKER");
            else
                snprintf(pValue, ValueSize, "%s",
                         Ctx.B.GetGameToHeadphones != NULL && Ctx.B.GetGameToHeadphones() ? "HEADPHONES" : "SPEAKER");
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
    if (Ctx.EditingVolume)
    {
        SetHint("UP/DOWN: CHANGE  A: DONE");
        return;
    }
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
    if (Ctx.RootSelected == kRow_GameSound)
    {
        if (Ctx.B.IsSpeakerLinkAvailable == NULL || !Ctx.B.IsSpeakerLinkAvailable())
            SetHint("NEEDS THE AUDIO FPGA UPDATE (18.39)");
        else
            SetHint("WHERE GAME SOUND GOES WHILE HEADPHONES ARE CONNECTED");
        return;
    }
    if (Ctx.RootSelected == kRow_Volume && !Ctx.EditingVolume)
    {
        SetHint("MUSIC LEVEL NEXT TO THE GAME. WHEEL = MASTER VOLUME");
        return;
    }
    if (Ctx.RootSelected == kRow_Aggressive && Ctx.B.GetAggressive != NULL)
    {
        SetHint(Ctx.B.GetAggressive() ? "ON: BT ON = TAKE HEADPHONES FROM OTHER DEVICES"
                                       : "OFF: RECONNECT ONLY IF CHROMATIC WAS LAST USED");
        return;
    }
    if (Ctx.RootSelected == kRow_Memory && Ctx.B.GetLargestFreeBlock != NULL)
    {
        snprintf(Text, sizeof(Text), "LARGEST FREE BLOCK %luK",
                 (unsigned long)(Ctx.B.GetLargestFreeBlock() / 1024));
        SetHint(Text);
        return;
    }
    if (pMusic->State != kAudioUI_MusicStopped)
    {
        if (pMusic->State == kAudioUI_MusicPaused && pMusic->Message[0] != '\0')
        {
            SetHint(pMusic->Message);
            return;
        }
        snprintf(Text, sizeof(Text), "%s %s  %lu:%02lu",
                 pMusic->State == kAudioUI_MusicPlaying ? ">" : "||", pMusic->Title,
                 (unsigned long)(pMusic->Elapsed_s / 60), (unsigned long)(pMusic->Elapsed_s % 60));
        SetHint(Text);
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

static void RootButton(Button_t Button, const AudioUIBtStatus_t *pBt, const AudioUIMusicStatus_t *pMusic)
{
    if (Ctx.EditingVolume)
    {
        const uint8_t V = Ctx.B.GetVolume();
        if (Button == kButton_Up && V < Ctx.B.MaxVolume) Ctx.B.SetVolume(V + 1);
        else if (Button == kButton_Down && V > 0) Ctx.B.SetVolume(V - 1);
        else if (Button == kButton_A || Button == kButton_B) Ctx.EditingVolume = false;
        return;
    }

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

        case kRow_Music:
            Ctx.Screen = kScreen_Library;
            Ctx.LibOpen = false;
            break;

        case kRow_PlayPause:
            if (pMusic->State == kAudioUI_MusicStopped)
            {
                Ctx.Screen = kScreen_Library;
                Ctx.LibOpen = false;
            }
            else Ctx.B.TogglePause();
            break;

        case kRow_Next:
            Ctx.B.Next();
            break;

        case kRow_Volume:
            Ctx.EditingVolume = true;
            break;

        case kRow_GameSound:
            if (Ctx.B.IsSpeakerLinkAvailable != NULL && Ctx.B.IsSpeakerLinkAvailable() &&
                Ctx.B.GetGameToHeadphones != NULL && Ctx.B.SetGameToHeadphones != NULL)
                Ctx.B.SetGameToHeadphones(!Ctx.B.GetGameToHeadphones());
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
// Music library screen
// ---------------------------------------------------------------------------
static void GetLibRow(size_t Index, char *pName, size_t NameSize, char *pValue, size_t ValueSize,
                      const AudioUIBtStatus_t *pBt, const AudioUIMusicStatus_t *pMusic)
{
    (void)pValue; (void)ValueSize; (void)pBt; (void)pMusic;
    SanitizeTitle(Ctx.B.NameAt(Index), Ctx.B.IsDirectory(Index), pName, NameSize);
}

static void OpenLibrary(void)
{
    size_t Count = 0;
    Ctx.LibError = Ctx.B.OpenLibrary(&Count);
    Ctx.LibCount = Ctx.LibError == ESP_OK ? Count : 0;
    Ctx.LibSelected = 0;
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
        snprintf(Text, sizeof(Text), "%s\n\n%s\nERRNO %d",
                 Ctx.LibError == ESP_ERR_NOT_FOUND ? "NO SD CARD INSTALLED" :
                 Ctx.LibError == ESP_ERR_TIMEOUT ? "SD CARD NOT RESPONDING" :
                 "COULD NOT READ SD CARD",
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
    else if (pMusic->State != kAudioUI_MusicStopped)
    {
        snprintf(Text, sizeof(Text), "%s %s", pMusic->State == kAudioUI_MusicPlaying ? ">" : "||", pMusic->Title);
        SetHint(Text);
    }
    else
    {
        snprintf(Text, sizeof(Text), "%u/%u", (unsigned)(Ctx.LibSelected + 1), (unsigned)Ctx.LibCount);
        SetHint(Text);
    }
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
            else
            {
                Ctx.B.CloseLibrary();
                Ctx.LibOpen = false;
                Ctx.Screen = kScreen_Root;
            }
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
            else
            {
                (void)Ctx.B.PlayIndex(Ctx.LibSelected);    // errors show in the hint line
            }
            break;
        case kButton_B:
            if (!Ctx.B.AtRoot())
            {
                size_t Count = 0, Selected = 0;
                const esp_err_t Result = Ctx.B.Parent(&Count, &Selected);
                SetLibResult(Result, Count, Selected);
            }
            else
            {
                Ctx.B.CloseLibrary();
                Ctx.LibOpen = false;
                Ctx.Screen = kScreen_Root;
            }
            break;
        default:
            break;
    }
}

// ---------------------------------------------------------------------------
// OSD callbacks
// ---------------------------------------------------------------------------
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

    AudioUIBtStatus_t Bt;
    AudioUIMusicStatus_t Music;
    Ctx.B.GetBtStatus(&Bt);
    Ctx.B.GetMusicStatus(&Music);

    // Only touch LVGL objects when something changed.
    if (Ctx.RenderValid && Bt.Generation == Ctx.SeenBtGen && Music.Generation == Ctx.SeenMusicGen &&
        !(Ctx.Screen == kScreen_Library && !Ctx.LibOpen))
    {
        return kOSD_Result_Ok;
    }
    Ctx.SeenBtGen = Bt.Generation;
    Ctx.SeenMusicGen = Music.Generation;
    Ctx.RenderValid = true;

    switch (Ctx.Screen)
    {
        case kScreen_Root:    DrawRoot(&Bt, &Music); break;
        case kScreen_Scan:    DrawScan(&Bt); break;
        case kScreen_Library: DrawLibrary(&Music); break;
    }
    return kOSD_Result_Ok;
}

OSD_Result_t AudioUI_OnButton(Button_t Button, ButtonState_t State, void *pArg)
{
    (void)pArg;
    if (State != kButtonState_Pressed || !Ctx.HaveBackend) return kOSD_Result_Ok;

    AudioUIBtStatus_t Bt;
    AudioUIMusicStatus_t Music;
    Ctx.B.GetBtStatus(&Bt);
    Ctx.B.GetMusicStatus(&Music);

    switch (Ctx.Screen)
    {
        case kScreen_Root:    RootButton(Button, &Bt, &Music); break;
        case kScreen_Scan:    ScanButton(Button, &Bt); break;
        case kScreen_Library: LibraryButton(Button); break;
    }
    Ctx.RenderValid = false;
    return kOSD_Result_Ok;
}

OSD_Result_t AudioUI_OnTransition(void *pArg)
{
    (void)pArg;
    if (Ctx.HaveBackend && Ctx.LibOpen) Ctx.B.CloseLibrary();
    Ctx.LibOpen = false;
    Ctx.Screen = kScreen_Root;
    Ctx.EditingVolume = false;
    Ctx.ConfirmForget = false;
    Ctx.RenderValid = false;
    DeleteObjects();
    return kOSD_Result_Ok;
}
