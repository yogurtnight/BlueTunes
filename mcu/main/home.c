#include "home.h"

#include "esp_system.h"

#include "audio_backend.h"
#include "audio_ui.h"
#include "button.h"
#include "cart_backup.h"
#include "pc_backup.h"
#include "sound_fx.h"
#include "fpga_tx.h"
#include "home_rom.h"
#include "home_ui.h"
#include "osd.h"
#include "rom_browser.h"
#include "virtual_cart.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#include <stdio.h>

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------
static const char *const kNvsNamespace = "home";
static const char *const kNvsKeyBootMenu = "boot_menu";

static bool BootMenu;
static volatile bool IdleActive;    // the HOME ROM runs: no game
static volatile bool Busy;          // switching (task running)
static volatile bool ReturnHome;    // HOME comes up when PC mode ends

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

static bool KeepsMenuOpen(void)
{
    return AudioUI_IsLocked();
}

static bool IsIdle(void)
{
    return IdleActive;
}

// Starts the HOME ROM, which is part of the firmware (no SD card needed; any
// running game is saved by the switch) and waits for it. Task context.
static esp_err_t StartIdle(void)
{
    AudioBackend_SetGameSilenced(true);         // no start-up chime
    AudioBackend_SetGbModeBoot(false);          // HOME itself boots normally
    AudioBackend_SetGameHeld(false);            // the load resets the core itself
    esp_err_t Result = VirtualCart_StartBuiltIn(kHomeRom, sizeof(kHomeRom));
    if (Result == ESP_OK)
    {
        for (int k = 0; k < 300 && VirtualCart_IsBusy(); ++k) vTaskDelay(pdMS_TO_TICKS(50));
        Result = VirtualCart_IsActive() ? ESP_OK : ESP_FAIL;
    }
    IdleActive = Result == ESP_OK;
    if (!IdleActive) AudioBackend_SetGameSilenced(false);
    printf("HOME %s (%s)\n", IdleActive ? "up, no game running" : "could not start", esp_err_to_name(Result));
    return Result;
}

bool Home_IsGameRunning(void)
{
    return !IdleActive;
}

bool Home_CanExitGame(void)
{
    return !IdleActive && !Busy;
}

void Home_BeforeGameStart(void)
{
    // An SD game replaces the HOME ROM by itself (or the held core at boot).
    IdleActive = false;
    AudioBackend_SetGameSilenced(false);
    if (AudioBackend_IsGameHeld())
    {
        AudioBackend_SetGameHeld(false);
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

static void ExitTask(void *pArg)
{
    (void)pArg;
    (void)StartIdle();
    Busy = false;
    vTaskDelete(NULL);
}

esp_err_t Home_ExitGame(void)
{
    if (!Home_CanExitGame()) return ESP_ERR_INVALID_STATE;
    Busy = true;
    if (xTaskCreate(ExitTask, "exit_game", 6 * 1024, NULL, 4, NULL) != pdPASS)
    {
        Busy = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

// ---------------------------------------------------------------------------
// ChroMagician (PC) mode
// ---------------------------------------------------------------------------
void Home_BeforePCMode(void)
{
    if (IdleActive || Busy || BootMenu || VirtualCart_IsActive()) ReturnHome = true;
}

void Home_HoldForPCMode(void)
{
    // PC mode lets go of the bus for a moment between file transfers too.
    if (ReturnHome && !AudioBackend_IsGameHeld()) AudioBackend_SetGameHeld(true);
}

bool Home_ReturnsAfterPCMode(void)
{
    return ReturnHome;
}

void Home_BeforePCModeEnds(void)
{
    if (VirtualCart_IsActive())
    {
        ReturnHome = false;             // it could not be stopped: it still runs
        return;
    }
    if (BootMenu) ReturnHome = true;
    if (!ReturnHome) return;
    AudioBackend_SetGameHeld(true);
    vTaskDelay(pdMS_TO_TICKS(50));      // the packet reaches the FPGA first
}

static void ReturnTask(void *pArg)
{
    (void)pArg;
    // Start-up may be bringing HOME up right now.
    for (int k = 0; k < 400 && Busy; ++k) vTaskDelay(pdMS_TO_TICKS(50));
    if (!(IdleActive && VirtualCart_IsActive()))
    {
        Busy = true;
        (void)StartIdle();
        Busy = false;
    }
    vTaskDelete(NULL);
}

void Home_AfterPCMode(void)
{
    if (!ReturnHome) return;
    ReturnHome = false;
    if (xTaskCreate(ReturnTask, "home_return", 6 * 1024, NULL, 4, NULL) != pdPASS)
    {
        IdleActive = false;
        AudioBackend_SetGameSilenced(false);
        AudioBackend_SetGameHeld(false);        // no memory: the cartridge
    }
}

// The FPGA drops a MENU toggle while any other button is down (so MENU+A
// combos don't toggle it). Switching to the cartridge takes milliseconds, so
// the A press that chose PLAY CARTRIDGE is usually still held: wait for it.
static void WaitForButtonsUp(void)
{
    const uint16_t kGameButtons = (1u << kButton_Start) | (1u << kButton_Select) |
        (1u << kButton_A) | (1u << kButton_B) | (1u << kButton_Up) |
        (1u << kButton_Down) | (1u << kButton_Left) | (1u << kButton_Right);
    for (int k = 0; k < 100 && (Button_GetHeld() & kGameButtons) != 0; ++k)
    {
        vTaskDelay(pdMS_TO_TICKS(30));
    }
    vTaskDelay(pdMS_TO_TICKS(100));     // a last report, and the cartridge settles
}

static volatile bool CartridgeGbMode;

static void CartridgeTask(void *pArg)
{
    (void)pArg;
    IdleActive = false;
    // GAME BOY MODE (FPGA 18.41+): the boot ROM reads it while the cartridge
    // boots, so it's set before the switch. Any cartridge: a dual-mode game
    // takes its Game Boy path, a color-only one shows its own "Color only"
    // screen, a Game Boy game starts as on a real Game Boy.
    AudioBackend_SetGbModeBoot(CartridgeGbMode);
    if (CartridgeGbMode) vTaskDelay(pdMS_TO_TICKS(50));      // the packet reaches the FPGA first
    const esp_err_t Result = VirtualCart_IsActive() ? VirtualCart_Stop() : ESP_OK;
    AudioBackend_SetGameSilenced(false);
    AudioBackend_SetGameHeld(false);
    printf("HOME play cartridge%s: %s\n", CartridgeGbMode ? " in GAME BOY MODE" : "", esp_err_to_name(Result));
    SoundFx_ResetGame();        // game sound check: a new game, a new level
    WaitForButtonsUp();
    (void)RomBrowser_CloseMenu();
    Busy = false;
    vTaskDelete(NULL);
}

static void PlayCartridge(void)
{
    CartridgeGbMode = false;
    Busy = true;
    if (xTaskCreate(CartridgeTask, "play_cart", 6 * 1024, NULL, 4, NULL) != pdPASS) Busy = false;
}

static void PlayCartridgeGbMode(void)
{
    CartridgeGbMode = true;
    Busy = true;
    if (xTaskCreate(CartridgeTask, "play_cart", 6 * 1024, NULL, 4, NULL) != pdPASS) Busy = false;
}

// BOOT MENU: the game is held from power-on (FPGA 18.40+); bring HOME up.
static void BootTask(void *pArg)
{
    (void)pArg;
    vTaskDelay(pdMS_TO_TICKS(1500));        // let the rest of start-up finish
    if (PCBackup_IsEnabled() || CartBackup_IsPCModeActive())
    {
        ReturnHome = true;                  // PC mode was left on: HOME after it
    }
    else if (StartIdle() != ESP_OK)
    {
        AudioBackend_SetGameHeld(false);    // it didn't start: the cartridge
    }
    Busy = false;
    vTaskDelete(NULL);
}

static const char *ResetReasonName(esp_reset_reason_t Reason)
{
    switch (Reason)
    {
        case ESP_RST_POWERON: return "power-on";
        case ESP_RST_EXT: return "reset pin";
        case ESP_RST_SW: return "software restart";
        case ESP_RST_PANIC: return "CRASH (panic)";
        case ESP_RST_INT_WDT: return "CRASH (interrupt watchdog)";
        case ESP_RST_TASK_WDT: return "CRASH (task watchdog)";
        case ESP_RST_WDT: return "CRASH (watchdog)";
        case ESP_RST_DEEPSLEEP: return "deep sleep";
        case ESP_RST_BROWNOUT: return "brownout (low power)";
        default: return "unknown";
    }
}

esp_err_t Home_Init(void)
{
    // Only a real power-on starts with no game running. After a crash or a
    // restart of this chip, the FPGA (and the game) kept going: leave it be,
    // or a Pokemon session would be cut off unsaved.
    const esp_reset_reason_t Reason = esp_reset_reason();
    const bool PowerOn = Reason == ESP_RST_POWERON;
    printf("BOOT ESP32 start: %s\n", ResetReasonName(Reason));

    nvs_handle_t Handle;
    uint8_t Saved = 0;
    if (nvs_open(kNvsNamespace, NVS_READONLY, &Handle) == ESP_OK)
    {
        (void)nvs_get_u8(Handle, kNvsKeyBootMenu, &Saved);
        nvs_close(Handle);
    }
    BootMenu = Saved != 0;
    const bool TakeOver = BootMenu && PowerOn;
    // Applied once the FPGA's version is known (18.40+ only).
    AudioBackend_SetBootHeld(TakeOver);
    printf("HOME boot menu %s%s\n", BootMenu ? "on" : "off",
           BootMenu && !PowerOn ? " (not shown: the ESP32 restarted, the game keeps running)" : "");

    static const HomeUIBackend_t Backend = {
        .IsGameHeld = IsIdle,
        .PlayCartridge = PlayCartridge,
        .PlayCartridgeGbMode = PlayCartridgeGbMode,
        .CanPlayGbMode = AudioBackend_CanBootGbMode,
        .GetBootMenu = GetBootMenu,
        .SetBootMenu = SetBootMenu,
        .ReopenMenu = ReopenMenu,
        .KeepsMenuOpen = KeepsMenuOpen,
    };
    HomeUI_RegisterBackend(&Backend);

    if (TakeOver)
    {
        Busy = true;
        if (xTaskCreate(BootTask, "home_boot", 6 * 1024, NULL, 4, NULL) != pdPASS)
        {
            Busy = false;
            AudioBackend_SetBootHeld(false);
        }
    }
    return ESP_OK;
}
