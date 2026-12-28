#pragma once

// SYSTEM: Extras. A opens its categories (Games, Applications) in place of the
// SYSTEM list. The lists are the table in extras.c: a new category or app is a
// new line there.

#include "osd_shared.h"

// One game or application: it covers the whole screen while it's open.
typedef struct {
    const char *pName;
    const char *pHint;                                      // NULL: how to open it
    bool OwnName;                                           // pName isn't translated
    bool IsButton;                                          // its row is a solid button (it isn't a game)
    uint16_t Buttons;                                       // it wants these, too (1 << kButton_...)
    bool (*Open)(void);                                     // false: can't
    void (*Draw)(lv_obj_t *pScreen, lv_color_t Accent);     // on every pass, also while the menu is closed
    bool (*OnButton)(Button_t Button);                      // a press; false: leave it
    void (*Close)(void);
} ExtrasApp_t;

// The menu item.
OSD_Result_t Extras_Draw(void *pArg);
OSD_Result_t Extras_OnButton(const Button_t Button, const ButtonState_t State, void *pArg);
OSD_Result_t Extras_OnTransition(void *pArg);

// The SYSTEM tab: Extras while it's open, else the tab as in about.h.
OSD_Result_t Extras_DrawTab(void *pArg);
OSD_Result_t Extras_OnTabButton(const Button_t Button, const ButtonState_t State, void *pArg);
OSD_Result_t Extras_OnTabTransition(void *pArg);
uint16_t Extras_ClaimedButtons(void);
