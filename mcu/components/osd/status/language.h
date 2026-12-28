#pragma once

#include "osd_shared.h"
#include "settings.h"

// HOME tab: the language of the menus. A: next, B: previous (used at once).
OSD_Result_t Language_Draw(void *pArg);
OSD_Result_t Language_OnButton(const Button_t Button, const ButtonState_t State, void *pArg);
OSD_Result_t Language_OnTransition(void *pArg);
OSD_Result_t Language_ApplySetting(SettingValue_t const *const pValue);
