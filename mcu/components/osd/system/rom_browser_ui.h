#pragma once

#include "esp_err.h"
#include "osd_shared.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// GAME BOY MODE (see gb_mode.h), as the list sees it.
typedef enum {
    kRomGbMode_Off,
    kRomGbMode_On,
    kRomGbMode_Forced,          // on, for a color-only game (asked for twice)
    kRomGbMode_ColorOnly,       // not without Force: the game needs a Color
    kRomGbMode_AlreadyGb,       // nothing to do: an original Game Boy game
    kRomGbMode_Failed,          // couldn't read the game or save the setting
} RomGbMode_t;

typedef enum {
    kRomRow_Game,
    kRomRow_Folder,
    kRomRow_Exit,               // "Exit Game"
    kRomRow_Show,               // which games are listed; leads to the choice
    kRomRow_Choice,
    kRomRow_Chosen,             // the choice that is on
    kRomRow_Group,              // a maker, say
    kRomRow_None,
} RomRow_t;

// What is known about a game. Texts: "" and numbers: 0 if not known.
typedef struct {
    char Title[96], Developer[48], Publisher[48];
    char Release[64];           // language, region, version
    const char *pGenre, *pKind, *pListedAs;     // texts of the menu
    uint16_t Year;
    uint8_t Month, Day, Players;
    bool Chromatic;
    bool CanSwitch;             // could be listed as the other kind
    bool Pending;               // more may be known in a moment
} RomDetails_t;

// Open, Enter and Parent return ESP_ERR_NOT_FINISHED while the list is being
// made: Busy has a text until it can be opened. They may fail and still give
// one row, "Exit Game": it needs no SD card. The reason is then shown below it.
typedef struct RomBrowserDataSource {
    esp_err_t (*Open)(size_t *pCount);
    const char *(*NameAt)(size_t Index);
    void (*Close)(void);
    esp_err_t (*Start)(size_t Index);
    bool (*IsDirectory)(size_t Index);
    // *pSelected: left alone for the first game.
    esp_err_t (*Enter)(size_t Index, size_t *pCount, size_t *pSelected);
    esp_err_t (*Parent)(size_t *pCount, size_t *pSelected);
    bool (*AtRoot)(void);
    // Optional: "Exit Game" at the top comes and goes with the game, not with
    // the list. True if that just changed; *pCount is then the new count, and
    // *pSelected follows its row.
    bool (*UpdateRows)(size_t *pCount, size_t *pSelected);
    // Optional (NULL: not offered).
    bool (*GbModeAt)(size_t Index);
    RomGbMode_t (*ToggleGbMode)(size_t Index, bool Force);
    RomRow_t (*RowKind)(size_t Index);          // NULL: folders, games, "Exit Game"
    bool (*Busy)(char *pText, size_t Size);
    bool (*CanJump)(void);                      // Left and Right: to the next letter
    size_t (*Jump)(size_t Index, bool Forward);
    bool (*Reading)(uint32_t *pDone, uint32_t *pTotal);     // new games, in the background
    esp_err_t (*Details)(size_t Index, RomDetails_t *pDetails);
    esp_err_t (*SwitchType)(size_t Index);
    const char *(*Question)(void);              // to ask before the list comes up, or NULL
    void (*Answer)(bool Yes);
    const char *(*Message)(void);               // something to say once, or NULL
} RomBrowserDataSource_t;

OSD_Result_t RomBrowserUI_Draw(void *pArg);
OSD_Result_t RomBrowserUI_OnButton(Button_t Button, ButtonState_t State,
                                   void *pArg);
OSD_Result_t RomBrowserUI_OnTransition(void *pArg);
uint16_t RomBrowserUI_ClaimedButtons(void);     // see MenuTab_t.fnClaimedButtons

void RomBrowserUI_RegisterDataSource(const RomBrowserDataSource_t *pSource);
void RomBrowserUI_SetProgress(uint32_t Completed, uint32_t Total);
bool RomBrowserUI_SetComplete(void);
void RomBrowserUI_SetError(esp_err_t Error);
