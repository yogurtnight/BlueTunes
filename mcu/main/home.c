#include "home.h"

#include "audio_backend.h"
#include "audio_ui.h"
#include "button.h"
#include "fpga_tx.h"
#include "home_ui.h"
#include "osd.h"
#include "rom_browser.h"
#include "rom_browser_ui.h"
#include "virtual_cart.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#include <stdio.h>

static const char *const kNvsNamespace = "home";
static const char *const kNvsKeyBootMenu = "boot_menu";

static bool BootMenu;

static void SaveBootMenu(bool On)
{
    nvs_handle_t Handle;
    if (nvs_open(kNvsNamespace, NVS_READWRITE, &Handle) != ESP_OK) return;
    (void)nvs_set_u8(Handle, kNvsKeyBootMenu, On ? 1 : 0);
    (void)nvs_commit(Handle);
    nvs_close(Handle);
}

static bool GetBootMenu(void) { return BootMenu; }

static void SetBootMenu(bool On)
{
    BootMenu = On;
    SaveBootMenu(On);
}

static void ReopenMenu(void)
{
    (void)FPGA_Tx_PulseButtons(kButtonBits_MenuEnAlt);
}

static void PlayCartridge(void)
{
    AudioBackend_SetGameHeld(false);
    (void)RomBrowser_CloseMenu();
}

static bool KeepsMenuOpen(void)
{
    return AudioUI_IsLocked();
}

bool Home_IsGameRunning(void)
{
    return !AudioBackend_IsGameHeld();
}

bool Home_CanExitGame(void)
{
    return AudioBackend_CanHoldGame() && !AudioBackend_IsGameHeld();
}

void Home_BeforeGameStart(void)
{
    if (!AudioBackend_IsGameHeld()) return;
    // The SD game's start-up resets the core itself and checks that the reset
    // was let go, so the hold has to be gone before it begins.
    AudioBackend_SetGameHeld(false);
    vTaskDelay(pdMS_TO_TICKS(50));
}

static void ExitTask(void *pArg)
{
    (void)pArg;
    esp_err_t Result = ESP_OK;
    if (VirtualCart_IsActive())
    {
        // Saves the battery save and clock, then the cartridge slot is back.
        Result = VirtualCart_Stop();
        printf("HOME exit SD game: %s\n", esp_err_to_name(Result));
    }
    if (Result == ESP_OK)
    {
        AudioBackend_SetGameHeld(true);
        RomBrowserUI_SetComplete();     // the list reloads (no EXIT GAME entry)
    }
    else
    {
        RomBrowserUI_SetError(Result);
    }
    vTaskDelete(NULL);
}

esp_err_t Home_ExitGame(void)
{
    if (!Home_CanExitGame()) return ESP_ERR_INVALID_STATE;
    if (xTaskCreate(ExitTask, "exit_game", 6 * 1024, NULL, 4, NULL) != pdPASS) return ESP_ERR_NO_MEM;
    return ESP_OK;
}

esp_err_t Home_Init(void)
{
    nvs_handle_t Handle;
    uint8_t Saved = 0;
    if (nvs_open(kNvsNamespace, NVS_READONLY, &Handle) == ESP_OK)
    {
        (void)nvs_get_u8(Handle, kNvsKeyBootMenu, &Saved);
        nvs_close(Handle);
    }
    BootMenu = Saved != 0;
    // Applied once the FPGA's version is known (18.40+ only).
    AudioBackend_SetBootHeld(BootMenu);
    printf("HOME boot menu %s\n", BootMenu ? "on" : "off");

    static const HomeUIBackend_t Backend = {
        .IsGameHeld = AudioBackend_IsGameHeld,
        .PlayCartridge = PlayCartridge,
        .GetBootMenu = GetBootMenu,
        .SetBootMenu = SetBootMenu,
        .ReopenMenu = ReopenMenu,
        .KeepsMenuOpen = KeepsMenuOpen,
    };
    HomeUI_RegisterBackend(&Backend);
    return ESP_OK;
}
