#pragma once

#include "dlist.h"
#include "lvgl.h"
#include "button.h"
#include "lang.h"
#include <stddef.h>
#include <stdint.h>

#define ARRAY_SIZE(x) (sizeof(x)/sizeof(x[0]))

// As always, thank you https://stackoverflow.com/a/3437484
#ifndef MIN
#define MIN(a, b)               \
    ({                          \
    __typeof__ (a) _a = (a);    \
    __typeof__ (b) _b = (b);    \
     _a < _b ? _a : _b;         \
    })
#endif

#ifndef MAX
#define MAX(a, b)               \
    ({                          \
    __typeof__ (a) _a = (a);    \
    __typeof__ (b) _b = (b);    \
     _a > _b ? _a : _b;         \
    })
#endif

// Only ever append to the end of this error list! Do not re-arrange members to ensure error codes remain consistent
// across firmware releases.
typedef enum OSD_Result {
    kOSD_Result_Unknown,
    kOSD_Result_Ok,

    kOSD_Result_Err_Start = INT16_MIN,
    kOSD_Result_Err_NullDataPtr,
    kOSD_Result_Err_DuplicateWidget,
    kOSD_Result_Err_MenuAlreadyInit,
    kOSD_Result_Err_InvalidTabID,
    kOSD_Result_Err_MenuTabAlreadyInit,
    kOSD_Result_Err_SettingKeyInvalid,
    kOSD_Result_Err_SettingUpdateFailed,
    kOSD_Result_Err_SettingReadFailed,
    kOSD_Result_Err_SettingInvalidWidth,
    kOSD_Result_Err_SettingsNVSNotLoaded,
    kOSD_Result_Err_SettingsNVSAlreadyLoaded,
    kOSD_Result_Err_UnexpectedSettingDataType,
    kOSD_Result_Err_CmdRegFailed,
    kOSD_Result_Err_FailedToReadSN,

    kOSD_Result_Err_FirstUserErr,
} OSD_Result_t;

typedef void (*fnOnUpdateCb_t)(void);
typedef OSD_Result_t (*fnOSDCb_t)(void* arg);
typedef OSD_Result_t (*fnOSDButtonCb_t)(const Button_t Button, const ButtonState_t State, void *arg);

typedef struct OSD_Widget {
    // The node must not be relocated as we use this for menu rearrangement.
    sys_dnode_t Node;

    sys_dnode_t FocusNode;
    void* pFocusNodeArg;

    // Each menu defines a set of callbacks to initialize and draw itself.
    // User may override after adding the menu item.

    fnOSDCb_t fnDraw;
    fnOSDCb_t fnOnTransition;
    fnOSDButtonCb_t fnOnButton;

    // A human-friendly name for the widget specified by the user.
    const char* Name;
} OSD_Widget_t;

OSD_Result_t OSD_Common_Init(void);

// The menus' language, with the line heights its letters need. Pages already
// on screen have to be made anew (MenuMgr_Refresh).
void OSD_SetLanguage(Lang_t Lang);

// The menus' draw functions run on every pass (~30 a second). LVGL marks the
// screen as changed whenever something is set, even to what it already was,
// so use these there: they do nothing when nothing changes.
void OSD_SetImage(lv_obj_t *pImage, const void *pSource);
void OSD_SetPos(lv_obj_t *pObj, lv_coord_t X, lv_coord_t Y);
void OSD_SetText(lv_obj_t *pLabel, const char *pText);          // copies the text
// The word on a toggle picture (at 77, 55): in English where the caller put it,
// in other languages centered in its half (words differ in length).
void OSD_ToggleText(lv_obj_t *pLabel, const char *pEnglish, bool On);
// On top of whatever overlaps it; the order of the rest doesn't matter.
void OSD_Raise(lv_obj_t *pObj);
lv_style_t* OSD_GetStyleTextWhite(void);
const lv_font_t *OSD_GetSmallLineFont(void);     // menu font with 8 px lines (tables)
lv_style_t* OSD_GetStyleTextGrey(void);
lv_style_t* OSD_GetStyleTextBlack(void);
lv_style_t* OSD_GetStyleTextWhite_L(void);

// Converts UTF-8 text into plain upper case ASCII (for the letters a playlist
// can be renamed with). Curly quotes and apostrophes, dashes and
// ellipses become their plain versions, accented letters lose the accent
// (E for e-acute, SS for sharp s), '_' becomes a space, and anything else that
// can't be shown becomes one '?'. Always terminates pOut (OutSize > 0).
void OSD_MenuText(const char *pIn, char *pOut, size_t OutSize);

// The font for names (songs, artists, albums, folders, games): Fusion Pixel
// 10px, with accented Latin, Greek, Cyrillic, punctuation and symbols, kana,
// kanji and Hangul. Its lines are 12 px; a capital's top is 3 px below the
// line's top (accents above that), the baseline 10 px below it.
const lv_font_t *OSD_GetNameFont(void);

// Scrolling for a label that may scroll (LV_LABEL_LONG_SCROLL_CIRCULAR): like
// most music players, it waits a moment, scrolls at a readable pace, and
// pauses again each time the name is back at its start. Call once, when the
// label is made (changing a style later restarts the scroll).
enum {
    kOSD_ScrollSpeed_pxps = 25,         // LVGL's default here was 43
    kOSD_ScrollStartDelay_ms = 1000,
    kOSD_ScrollPause_ms = 1000,
};
void OSD_SetScrollStyle(lv_obj_t *pLabel);

// UTF-8 text for the name font, kept as it is: valid characters pass through
// (cut on a character boundary to fit), control characters become spaces and
// malformed bytes U+FFFD. An accent that is a character of its own (names from
// a Mac) is joined to its letter. With FileName, '_' becomes a space too.
// Always terminates pOut (OutSize > 0).
void OSD_NameText(const char *pIn, char *pOut, size_t OutSize, bool FileName);

// Bytes of the letter pText starts with, its accents included.
size_t OSD_LetterBytes(const char *pText);
