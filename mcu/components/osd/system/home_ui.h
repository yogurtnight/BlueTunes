#pragma once

// HOME screen: shown whenever no game is running (the game is held in reset
// by the FPGA): at power-on with BOOT MENU on, and after EXIT GAME.
//
//   PLAY CARTRIDGE   boots the cartridge and closes the menu
//   GB MODE CART     the same, in GAME BOY MODE (FPGA 18.41+; hidden otherwise)
//   SD GAMES         the BACKUPS tab (picking a game starts it)
//   MUSIC MODE       the AUDIO tab's full-screen player
//   SETTINGS         the menu's first tab
//   BOOT MENU: ON    this screen at power-on, or boot the cartridge directly
//
// It takes over the whole menu while it is up (menu_mgr asks HomeUI first).
// While no game runs the menu can't stay closed: it is opened again.
//
// Like the other tabs it reaches the firmware through function pointers.

#include "osd_shared.h"
#include "lvgl.h"

#include <stdbool.h>

typedef struct HomeUIBackend {
    bool (*IsGameHeld)(void);           // no game running right now
    void (*PlayCartridge)(void);        // let the cartridge boot, close the menu
    void (*PlayCartridgeGbMode)(void);  // the same, as on an original Game Boy (optional)
    bool (*CanPlayGbMode)(void);        // optional: NULL or false hides that row
    bool (*GetBootMenu)(void);
    void (*SetBootMenu)(bool On);
    void (*ReopenMenu)(void);
    bool (*KeepsMenuOpen)(void);        // someone else (MUSIC MODE's lock) reopens it
} HomeUIBackend_t;

void HomeUI_RegisterBackend(const HomeUIBackend_t *pBackend);

// What to show after HOME (set by HomeUI_OnButton; menu_mgr acts on it).
typedef enum {
    kHomeUI_GoNowhere,
    kHomeUI_GoSdGames,
    kHomeUI_GoMusic,
    kHomeUI_GoSettings,
} HomeUIGo_t;

// Called by menu_mgr on every menu draw, also while the menu is closed.
// Returns true while HOME owns the screen (menu_mgr then draws no tab).
// *pEntered is set the first time it takes over, so the tab shown before can
// clean up.
// *pGo: where to go when MENU was pressed on HOME (kHomeUI_GoNowhere: nowhere).
bool HomeUI_Update(lv_obj_t *pScreen, lv_color_t Accent, bool *pEntered, HomeUIGo_t *pGo);
bool HomeUI_IsActive(void);
// Button while HOME is up. Returns where to go next (kHomeUI_GoNowhere: stay).
HomeUIGo_t HomeUI_OnButton(Button_t Button, ButtonState_t State);
