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

// Open, Enter and Parent may fail and still give one row, "Exit Game": it
// needs no SD card. The reason is then shown below it.
typedef struct RomBrowserDataSource {
    esp_err_t (*Open)(size_t *pCount);
    const char *(*NameAt)(size_t Index);
    void (*Close)(void);
    esp_err_t (*Start)(const char *pName);
    bool (*IsDirectory)(size_t Index);
    esp_err_t (*Enter)(size_t Index, size_t *pCount);
    esp_err_t (*Parent)(size_t *pCount, size_t *pSelected);
    bool (*AtRoot)(void);
    // Optional: "Exit Game" at the top comes and goes with the game, not with
    // the list. True if that just changed; *pCount is then the new count.
    bool (*UpdateRows)(size_t *pCount);
    // Optional (NULL: not offered).
    bool (*GbModeAt)(size_t Index);
    RomGbMode_t (*ToggleGbMode)(size_t Index, bool Force);
} RomBrowserDataSource_t;

OSD_Result_t RomBrowserUI_Draw(void *pArg);
OSD_Result_t RomBrowserUI_OnButton(Button_t Button, ButtonState_t State,
                                   void *pArg);
OSD_Result_t RomBrowserUI_OnTransition(void *pArg);

void RomBrowserUI_RegisterDataSource(const RomBrowserDataSource_t *pSource);
void RomBrowserUI_SetProgress(uint32_t Completed, uint32_t Total);
bool RomBrowserUI_SetComplete(void);
void RomBrowserUI_SetError(esp_err_t Error);
