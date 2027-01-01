#include "osd_default.h"

#include "battery.h"
#include "menu_mgr.h"
#include "tab_shared.h"
#include "tab_list.h"
#include "tab_dots.h"
#include "tab_table.h"
#include "status/fw.h"
#include "status/brightness.h"
#include "status/language.h"
#include "controls/dpad_ctl.h"
#include "controls/hotkeys.h"
#include "palette/style.h"
#include "display/color_correct_lcd.h"
#include "display/color_correct_usb.h"
#include "display/frameblend.h"
#include "display/frameblend.h"
#include "display/low_batt_icon_ctl.h"
#include "display/screen_transit_ctl.h"
#include "system/silent.h"
#include "system/player_num.h"
#include "system/serial_num.h"
#include "system/cart_backup_ui.h"
#include "system/pc_backup_mode.h"
#include "system/rom_browser_ui.h"
#include "system/audio_ui.h"
#include "system/about.h"
#include "system/extras.h"
#include "osd.h"
#include "osd_shared.h"
#include "esp_log.h"

static const char *TAG = "OSDDef";

LV_IMG_DECLARE(menu_status);
LV_IMG_DECLARE(menu_display);
LV_IMG_DECLARE(menu_controls);
LV_IMG_DECLARE(menu_palette);
LV_IMG_DECLARE(menu_system);

static void CreateMenuStatus(lv_obj_t *const pScreen);
static void CreateMenuDisplay(lv_obj_t *const pScreen);
static void CreateMenuControls(lv_obj_t *const pScreen);
static void CreateMenuPalette(lv_obj_t *const pScreen);
static void CreateMenuSystem(lv_obj_t *const pScreen);
static void CreateMenuBackups(void);
static void CreateMenuAudio(void);

void OSD_Default_Init(lv_obj_t *const pScreen)
{
    static OSD_Widget_t MenuMgr = {
        .Name = "MenuMgr",
    };

    OSD_Result_t eResult = MenuMgr_Initialize(&MenuMgr, pScreen);

    if (eResult != kOSD_Result_Ok)
    {
        ESP_LOGE(TAG, "Menu manager init failed: %d", eResult);
        return;
    }

    static OSD_Widget_t Battery = {
        .Name = "Battery",
    };

    if ((eResult = Battery_Init(&Battery)) != kOSD_Result_Ok)
    {
        ESP_LOGE(TAG, "Battery widget init failed %d", eResult);
        return;
    }

    CreateMenuStatus(pScreen);
    CreateMenuDisplay(pScreen);
    CreateMenuControls(pScreen);
    CreateMenuPalette(pScreen);
    CreateMenuSystem(pScreen);
    CreateMenuBackups();
    CreateMenuAudio();

    OSD_AddWidget(&Battery);
    OSD_AddWidget(&MenuMgr);

    ESP_LOGI(TAG, "Default OSD init OK");
}

static void CreateMenuStatus(lv_obj_t *const pScreen)
{
    static TabCollection_t StatusList;
    TabCollection_t *pList = &StatusList;
    OSD_Result_t eResult;

    sys_dlist_init(&StatusList.WidgetList);

    static MenuTab_t Tab_Status = {
        .Widget = {
            .Name = "MenuStatus",
            .fnDraw = TabList_Draw,
            .fnOnButton = Tab_OnButton,
            .fnOnTransition =  TabList_OnTransition,
        },
        .pImageDesc = &menu_status,
        .Menu = &StatusList
    };
    Tab_Status.Accent = lv_color_make(0xFF, 0, 0);

    if ((eResult = MenuMgr_AddTab(kTabID_Status, &Tab_Status)) != kOSD_Result_Ok)
    {
        ESP_LOGE(TAG, "%s widget init failed %d", Tab_Status.Widget.Name, eResult);
        return;
    }

    static TabItem_t Brightness = {
        .Widget = {
            .Name = "Brightness",
            .fnDraw = Brightness_Draw,
            .fnOnTransition = Brightness_OnTransition,
            .fnOnButton = Brightness_OnButton,
        },
    };

    if ((eResult = Tab_AddItem(pList, &Brightness, pScreen)) != kOSD_Result_Ok)
    {
        ESP_LOGE(TAG, "%s tab item init failed %d", Tab_Status.Widget.Name, eResult);
        return;
    }

    static TabItem_t SilentMode = {
        .Widget = {
            .Name = "Silent Mode",
            .fnDraw = SilentMode_Draw,
            .fnOnButton = SilentMode_OnButton,
            .fnOnTransition = SilentMode_OnTransition,
        },
    };

    if ((eResult = Tab_AddItem(pList, &SilentMode, pScreen)) != kOSD_Result_Ok)
    {
        ESP_LOGE(TAG, "%s tab item init failed %d", SilentMode.Widget.Name, eResult);
        return;
    }

    static TabItem_t Language = {
        .Widget = {
            .Name = "Language",
            .fnDraw = Language_Draw,
            .fnOnButton = Language_OnButton,
            .fnOnTransition = Language_OnTransition,
        },
    };

    if ((eResult = Tab_AddItem(pList, &Language, pScreen)) != kOSD_Result_Ok)
    {
        ESP_LOGE(TAG, "%s tab item init failed %d", Language.Widget.Name, eResult);
        return;
    }

}

static void CreateMenuDisplay(lv_obj_t *const pScreen)
{
    static TabCollection_t DisplayList;
    TabCollection_t *pList = &DisplayList;
    OSD_Result_t eResult;

    sys_dlist_init(&DisplayList.WidgetList);

    static MenuTab_t Tab_Display = {
        .Widget = {
            .Name = "MenuDisplay",
            .fnDraw = TabList_Draw,
            .fnOnButton = Tab_OnButton,
            .fnOnTransition =  TabList_OnTransition,
        },
        .pImageDesc = &menu_display,
        .Menu = &DisplayList,
    };
    Tab_Display.Accent = lv_color_make(0xFF, 0xFF, 0);

    if ((eResult = MenuMgr_AddTab(kTabID_Display, &Tab_Display)) != kOSD_Result_Ok)
    {
        ESP_LOGE(TAG, "%s widget init failed %d", Tab_Display.Widget.Name, eResult);
        return;
    }

    static TabItem_t FrameBlending = {
        .Widget = {
            .Name = "Frame Blend",
            .fnDraw = FrameBlend_Draw,
            .fnOnButton = FrameBlend_OnButton,
            .fnOnTransition = FrameBlend_OnTransition,
        },
    };

    if ((eResult = Tab_AddItem(pList, &FrameBlending, pScreen)) != kOSD_Result_Ok)
    {
        ESP_LOGE(TAG, "%s tab item init failed %d", FrameBlending.Widget.Name, eResult);
        return;
    }

    #ifdef ENABLE_COLOR_CORRECTION
    static TabItem_t ColorCorrection_LCD = {
        .Widget = {
            .Name = "LCD Color",
            .fnDraw = ColorCorrectLCD_Draw,
            .fnOnButton = ColorCorrectLCD_OnButton,
            .fnOnTransition = ColorCorrectLCD_OnTransition,
        },
    };

    if ((eResult = Tab_AddItem(pList, &ColorCorrection_LCD, pScreen)) != kOSD_Result_Ok)
    {
        ESP_LOGE(TAG, "%s tab item init failed %d", ColorCorrection_LCD.Widget.Name, eResult);
        return;
    }
    #endif

    static TabItem_t ColorCorrection_USB = {
        .Widget = {
            .Name = "Streaming",
            .fnDraw = ColorCorrectUSB_Draw,
            .fnOnButton = ColorCorrectUSB_OnButton,
            .fnOnTransition = ColorCorrectUSB_OnTransition,
        },
    };

    if ((eResult = Tab_AddItem(pList, &ColorCorrection_USB, pScreen)) != kOSD_Result_Ok)
    {
        ESP_LOGE(TAG, "%s tab item init failed %d", ColorCorrection_USB.Widget.Name, eResult);
        return;
    }

    static TabItem_t ScreenTransitCtl = {
        .Widget = {
            .Name = "Transitions",
            .fnDraw = ScreenTransitCtl_Draw,
            .fnOnButton = ScreenTransitCtl_OnButton,
            .fnOnTransition = ScreenTransitCtl_OnTransition,
        },
    };

    if ((eResult = Tab_AddItem(pList, &ScreenTransitCtl, pScreen)) != kOSD_Result_Ok)
    {
        ESP_LOGE(TAG, "%s tab item init failed %d", ScreenTransitCtl.Widget.Name, eResult);
        return;
    }

    static TabItem_t LowBattIconCtl = {
        .Widget = {
            .Name = "Low Battery",
            .fnDraw = LowBattIconCtl_Draw,
            .fnOnButton = LowBattIconCtl_OnButton,
            .fnOnTransition = LowBattIconCtl_OnTransition,
        },
    };

    if ((eResult = Tab_AddItem(pList, &LowBattIconCtl, pScreen)) != kOSD_Result_Ok)
    {
        ESP_LOGE(TAG, "%s tab item init failed %d", LowBattIconCtl.Widget.Name, eResult);
        return;
    }
}

static void CreateMenuControls(lv_obj_t *const pScreen)
{
    static TabCollection_t ControlsList;
    TabCollection_t *pList = &ControlsList;

    sys_dlist_init(&ControlsList.WidgetList);
    static MenuTab_t Tab_Controls = {
        .Widget = {
            .Name = "MenuControls",
            .fnDraw = TabDot_Draw,
            .fnOnButton = Tab_OnButton,
            .fnOnTransition =  TabDot_OnTransition,
        },
        .Menu = &ControlsList,
        .pImageDesc = &menu_controls,
    };
    Tab_Controls.Accent = lv_color_make(0, 0xCC, 0xFF);

    OSD_Result_t eResult;

    static TabItem_t DPad = {
        .Widget = {
            .Name = "D-Pad",
            .fnDraw = DPadCtl_Draw,
            .fnOnTransition = DPadCtl_OnTransition,
            .fnOnButton = DPadCtl_OnButton,
        },
    };

    if ((eResult = Tab_AddItem(pList, &DPad, pScreen)) != kOSD_Result_Ok)
    {
        ESP_LOGE(TAG, "%s tab item init failed %d", DPad.Widget.Name, eResult);
        return;
    }

    static TabItem_t HotKeys = {
        .Widget = {
            .Name = "HotKeys",
            .fnDraw = HotKeys_Draw,
            .fnOnTransition = HotKeys_OnTransition,
            .fnOnButton = HotKeys_OnButton,
        },
    };

    if ((eResult = Tab_AddItem(pList, &HotKeys, pScreen)) != kOSD_Result_Ok)
    {
        ESP_LOGE(TAG, "%s tab item init failed %d", DPad.Widget.Name, eResult);
        return;
    }

    if ((eResult = MenuMgr_AddTab(kTabID_Controls, &Tab_Controls)) != kOSD_Result_Ok)
    {
        ESP_LOGE(TAG, "%s widget init failed %d", Tab_Controls.Widget.Name, eResult);
        return;
    }

}

static void CreateMenuPalette(lv_obj_t *const pScreen)
{
    static TabCollection_t PaletteList;
    TabCollection_t *pList = &PaletteList;
    OSD_Result_t eResult;

    sys_dlist_init(&PaletteList.WidgetList);

    static MenuTab_t Tab_Palette = {
        .Widget = {
            .Name = "MenuPalette",
            .fnDraw = TabTable_Draw,
            .fnOnButton = Tab_OnButton, 
            .fnOnTransition =  TabList_OnTransition,  // TabTable has same object lifetime behavior as TabList
        },
        .pImageDesc = &menu_palette,
        .Menu = &PaletteList,
    };
    Tab_Palette.Accent = lv_color_make(0x92, 0x4E, 0xD7);  // Unused in actual selection

    static TabItem_t PaletteOpts[kNumPalettes];
    const char *PaletteStyleNames[kNumPalettes] = {
        [kPalette_Default]   = "Default",
        [kPalette_Brown]     = "Brown",          // Up
        [kPalette_Blue]      = "Blue",           // Left
        [kPalette_Pastel]    = "Pastel",         // Down
        [kPalette_Green]     = "Green",          // Right
        [kPalette_Red]       = "Red",            // Up + A
        [kPalette_DarkBlue]  = "Dark Blue",      // Left + A 
        [kPalette_Orange]    = "Orange",         // Down + A
        [kPalette_DarkGreen] = "Dark Green",     // Right + A
        [kPalette_DarkBrown] = "Dark Brown",     // Up + B
        [kPalette_Grayscale] = "Grayscale",      // Left + B
        [kPalette_Yellow]    = "Yellow",         // Down + B
        [kPalette_Negative]  = "Negative",       // Right + B
        [kPalette_DMG1]      = "DMG 1",  // Right + A + B
        [kPalette_DMG2]      = "DMG 2"   // Left + A + B
    };

    for (StyleID_t ID = 0; ID < kNumPalettes; ID++)
    {
        PaletteOpts[ID] = (TabItem_t){
            .Widget = {
                .Name = PaletteStyleNames[ID],
                .fnDraw = Style_Draw,
                .fnOnButton = Style_OnButton,
                .fnOnTransition = Style_OnTransition,
            },
        };

        if ((eResult = Tab_AddItem(pList, &PaletteOpts[ID], pScreen)) != kOSD_Result_Ok)
        {
            ESP_LOGE(TAG, "%s tab item init failed %d", PaletteOpts[ID].Widget.Name, eResult);
            return;
        }
    }

    if ((eResult = MenuMgr_AddTab(kTabID_Palette, &Tab_Palette)) != kOSD_Result_Ok)
    {
        ESP_LOGE(TAG, "%s widget init failed %d", Tab_Palette.Widget.Name, eResult);
        return;
    }
}

static void CreateMenuSystem(lv_obj_t *const pScreen)
{
    static TabCollection_t SystemList;
    TabCollection_t *pList = &SystemList;
    OSD_Result_t eResult;

    sys_dlist_init(&SystemList.WidgetList);

    static MenuTab_t Tab_System = {
        .Widget = {
            .Name = "MenuSystem",
            .fnDraw = Extras_DrawTab,
            .fnOnButton = Extras_OnTabButton,
            .fnOnTransition = Extras_OnTabTransition,
        },
        .pImageDesc = &menu_system,
        .Menu = &SystemList,
        .fnClaimedButtons = Extras_ClaimedButtons,
    };
    Tab_System.Accent = lv_color_make(0xFF, 0x33, 0x99);

    static TabItem_t Firmware = {
        .Widget = {
            .Name = "Firmware",
            .fnDraw = Firmware_Draw,
            .fnOnTransition = Firmware_OnTransition,
            .fnOnButton = Firmware_OnButton,
        },
    };

    if ((eResult = Tab_AddItem(pList, &Firmware, pScreen)) != kOSD_Result_Ok)
    {
        ESP_LOGE(TAG, "%s tab item init failed %d", Firmware.Widget.Name, eResult);
        return;
    }

    static TabItem_t PlayerNum = {
        .Widget = {
            .Name = "Player #",
            .fnDraw = PlayerNum_Draw,
            .fnOnButton = PlayerNum_OnButton,
            .fnOnTransition = PlayerNum_OnTransition,
        },
    };

    if ((eResult = Tab_AddItem(pList, &PlayerNum, pScreen)) != kOSD_Result_Ok)
    {
        ESP_LOGE(TAG, "%s tab item init failed %d", PlayerNum.Widget.Name, eResult);
        return;
    }

    static TabItem_t CartBackup = {
        .Widget = {
            .Name = "Cart Backup",
            .fnDraw = CartBackupUI_Draw,
            .fnOnButton = CartBackupUI_OnButton,
            .fnOnTransition = CartBackupUI_OnTransition,
        },
    };

    if ((eResult = Tab_AddItem(pList, &CartBackup, pScreen)) != kOSD_Result_Ok)
    {
        ESP_LOGE(TAG, "%s tab item init failed %d", CartBackup.Widget.Name,
                 eResult);
        return;
    }

    static TabItem_t PCBackupMode = {
        .Widget = {
            .Name = "C. Magician",
            .fnDraw = PCBackupMode_Draw,
            .fnOnButton = PCBackupMode_OnButton,
            .fnOnTransition = PCBackupMode_OnTransition,
        },
    };

    if ((eResult = Tab_AddItem(pList, &PCBackupMode, pScreen)) !=
        kOSD_Result_Ok)
    {
        ESP_LOGE(TAG, "%s tab item init failed %d",
                 PCBackupMode.Widget.Name, eResult);
        return;
    }

    if (SerialNum_IsPresent())
    {
        static TabItem_t SerialNumber = {
            .Widget = {
                .Name = "Serial #",
                .fnDraw = SerialNum_Draw,
                .fnOnTransition = SerialNum_OnTransition,
            },
        };

        if ((eResult = Tab_AddItem(pList, &SerialNumber, pScreen)) != kOSD_Result_Ok)
        {
            ESP_LOGE(TAG, "%s tab item init failed %d", SerialNumber.Widget.Name, eResult);
            return;
        }
    }

    static TabItem_t Extras = {
        .Widget = {
            .Name = "Extras",
            .fnDraw = Extras_Draw,
            .fnOnButton = Extras_OnButton,
            .fnOnTransition = Extras_OnTransition,
        },
    };

    if ((eResult = Tab_AddItem(pList, &Extras, pScreen)) != kOSD_Result_Ok)
    {
        ESP_LOGE(TAG, "%s tab item init failed %d", Extras.Widget.Name, eResult);
        return;
    }

    static TabItem_t About = {
        .Widget = {
            .Name = "About",
            .fnDraw = About_Draw,
            .fnOnButton = About_OnButton,
            .fnOnTransition = About_OnTransition,
        },
    };

    if ((eResult = Tab_AddItem(pList, &About, pScreen)) != kOSD_Result_Ok)
    {
        ESP_LOGE(TAG, "%s tab item init failed %d", About.Widget.Name, eResult);
        return;
    }

    if ((eResult = MenuMgr_AddTab(kTabID_System, &Tab_System)) != kOSD_Result_Ok)
    {
        ESP_LOGE(TAG, "%s widget init failed %d", Tab_System.Widget.Name, eResult);
        return;
    }
}

static void CreateMenuBackups(void)
{
    static MenuTab_t Backups = {
        .Widget = {
            .Name = "Backups",
            .fnDraw = RomBrowserUI_Draw,
            .fnOnButton = RomBrowserUI_OnButton,
            .fnOnTransition = RomBrowserUI_OnTransition,
        },
        .fnClaimedButtons = RomBrowserUI_ClaimedButtons,
        .pImageDesc = &menu_system,
    };
    Backups.Accent = lv_color_make(0x66, 0xFF, 0x66);
    const OSD_Result_t Result = MenuMgr_AddTab(kTabID_Backups, &Backups);
    if (Result != kOSD_Result_Ok)
    {
        ESP_LOGE(TAG, "BACKUPS menu init failed %d", Result);
    }
}

static void CreateMenuAudio(void)
{
    static MenuTab_t Audio = {
        .Widget = {
            .Name = "Audio",
            .fnDraw = AudioUI_Draw,
            .fnOnButton = AudioUI_OnButton,
            .fnOnTransition = AudioUI_OnTransition,
        },
        .pImageDesc = &menu_system,
        .fnClaimedButtons = AudioUI_ClaimedButtons,
    };

    Audio.Accent = lv_color_make(0x33, 0xCC, 0xFF);
    const OSD_Result_t Result = MenuMgr_AddTab(kTabID_Audio, &Audio);
    if (Result != kOSD_Result_Ok)
    {
        ESP_LOGE(TAG, "AUDIO menu init failed %d", Result);
    }
}
