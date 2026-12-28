#pragma once

// SYSTEM: About. The page beside the menu shows the version; A opens the
// credits in place of the menu, UP/DOWN scroll them and B goes back.

#include "osd_shared.h"

// The menu item.
OSD_Result_t About_Draw(void *pArg);
OSD_Result_t About_OnButton(const Button_t Button, const ButtonState_t State, void *pArg);
OSD_Result_t About_OnTransition(void *pArg);

// The SYSTEM tab: its list, or the credits while they're open.
OSD_Result_t About_DrawTab(void *pArg);
OSD_Result_t About_OnTabButton(const Button_t Button, const ButtonState_t State, void *pArg);
OSD_Result_t About_OnTabTransition(void *pArg);
uint16_t About_ClaimedButtons(void);
