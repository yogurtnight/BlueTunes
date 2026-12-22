#include "home.h"

#include "esp_system.h"

#include "audio_backend.h"
#include "audio_ui.h"
#include "button.h"
#include "sound_fx.h"
#include "fpga_tx.h"
#include "home_ui.h"
#include "osd.h"
#include "rom_browser.h"
#include "sd_card.h"
#include "virtual_cart.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

// ---------------------------------------------------------------------------
// "No game" is a tiny built-in ROM running as an SD game: it only turns the
// picture on (black). The menu is drawn into the game's picture, so with the
// core held in reset (the first try) it was simply invisible. The ROM is
// written to the SD card once, outside the BACKUPS folder so it isn't listed.
// ---------------------------------------------------------------------------
static const char *const kIdlePath = "/sdcard/CHROMAGIC/HOME.GB";
enum { kIdleRomSize = 32 * 1024, kIdleVersion = 2, kIdleHeadSize = 0x170 };

static const uint8_t kLogo[48] = {
    0xce, 0xed, 0x66, 0x66, 0xcc, 0x0d, 0x00, 0x0b,
    0x03, 0x73, 0x00, 0x83, 0x00, 0x0c, 0x00, 0x0d,
    0x00, 0x08, 0x11, 0x1f, 0x88, 0x89, 0x00, 0x0e,
    0xdc, 0xcc, 0x6e, 0xe6, 0xdd, 0xdd, 0xd9, 0x99,
    0xbb, 0xbb, 0x67, 0x63, 0x6e, 0x0e, 0xec, 0xcc,
    0xdd, 0xdc, 0x99, 0x9f, 0xbb, 0xb9, 0x33, 0x3e,
};

// At 0x150: wait for vertical blank, make every background palette black,
// then loop forever. The picture is never switched off: on the Chromatic
// that breaks the LCD stream (version 1 did, and the screen filled with
// green lines).
static const uint8_t kIdleCode[] = {
    0xF3,               // di
    0xF0, 0x44,         // wait: ldh a, [LY]
    0xFE, 0x90,         // cp 144
    0x20, 0xFA,         // jr nz, wait
    0x3E, 0x80,         // ld a, $80
    0xE0, 0x68,         // ldh [BCPS], a      palette index 0, auto-increment
    0x06, 0x40,         // ld b, 64
    0xAF,               // xor a
    0xE0, 0x69,         // loop: ldh [BCPD], a   black
    0x05,               // dec b
    0x20, 0xFB,         // jr nz, loop
    0x18, 0xFE,         // jr @ (forever)
};

static void MakeIdleHead(uint8_t Head[kIdleHeadSize])
{
    memset(Head, 0, kIdleHeadSize);
    Head[0x100] = 0x00;                     // nop
    Head[0x101] = 0xC3;                     // jp $0150
    Head[0x102] = 0x50;
    Head[0x103] = 0x01;
    memcpy(&Head[0x104], kLogo, sizeof(kLogo));
    memcpy(&Head[0x134], "CHROMAGIC", 9);
    Head[0x143] = 0x80;                     // works on Game Boy Color
    Head[0x147] = 0x00;                     // ROM only
    Head[0x148] = 0x00;                     // 32 KB
    Head[0x149] = 0x00;                     // no save RAM
    Head[0x14A] = 0x01;
    Head[0x14C] = kIdleVersion;
    uint8_t Check = 0;
    for (int k = 0x134; k <= 0x14C; ++k) Check = (uint8_t)(Check - Head[k] - 1);
    Head[0x14D] = Check;
    memcpy(&Head[0x150], kIdleCode, sizeof(kIdleCode));
    uint16_t Sum = 0;                       // everything else in the ROM is 0
    for (int k = 0; k < kIdleHeadSize; ++k)
        if (k != 0x14E && k != 0x14F) Sum = (uint16_t)(Sum + Head[k]);
    Head[0x14E] = (uint8_t)(Sum >> 8);
    Head[0x14F] = (uint8_t)Sum;
}

// Writes the ROM if it's missing or from another version.
static esp_err_t EnsureIdleRom(void)
{
    static bool Checked;
    if (Checked) return ESP_OK;
    sdmmc_card_t *pCard = NULL;
    esp_err_t Result = SDCard_Mount(&pCard);
    if (Result != ESP_OK) return Result;

    bool Good = false;
    FILE *pFile = fopen(kIdlePath, "rb");
    if (pFile != NULL)
    {
        uint8_t Version = 0xFF;
        struct stat St;
        Good = stat(kIdlePath, &St) == 0 && St.st_size == kIdleRomSize &&
               fseek(pFile, 0x14C, SEEK_SET) == 0 && fread(&Version, 1, 1, pFile) == 1 &&
               Version == kIdleVersion;
        fclose(pFile);
    }
    if (!Good)
    {
        mkdir("/sdcard/CHROMAGIC", 0777);
        uint8_t *pHead = malloc(kIdleHeadSize);
        pFile = pHead != NULL ? fopen(kIdlePath, "wb") : NULL;
        if (pFile == NULL)
        {
            Result = pHead == NULL ? ESP_ERR_NO_MEM : ESP_FAIL;
        }
        else
        {
            MakeIdleHead(pHead);
            size_t Written = fwrite(pHead, 1, kIdleHeadSize, pFile);
            memset(pHead, 0, kIdleHeadSize);
            while (Written < kIdleRomSize)
            {
                const size_t n = kIdleRomSize - Written < kIdleHeadSize ? kIdleRomSize - Written : kIdleHeadSize;
                if (fwrite(pHead, 1, n, pFile) != n) break;
                Written += n;
            }
            if (fclose(pFile) != 0 || Written != kIdleRomSize) Result = ESP_FAIL;
            printf("HOME wrote %s: %s\n", kIdlePath, Result == ESP_OK ? "ok" : "failed");
        }
        free(pHead);
    }
    const esp_err_t Unmount = SDCard_Unmount(pCard);
    if (Result == ESP_OK) Result = Unmount;
    if (Result == ESP_OK) Checked = true;
    return Result;
}

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------
static const char *const kNvsNamespace = "home";
static const char *const kNvsKeyBootMenu = "boot_menu";

static bool BootMenu;
static volatile bool IdleActive;    // the HOME ROM runs: no game
static volatile bool Busy;          // switching (task running)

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

// Starts the HOME ROM (any running game is saved by the switch) and waits
// for it. Task context.
static esp_err_t StartIdle(void)
{
    esp_err_t Result = EnsureIdleRom();
    if (Result == ESP_OK)
    {
        AudioBackend_SetGameSilenced(true);     // no start-up chime
        AudioBackend_SetGbModeBoot(false);      // HOME itself boots normally
        AudioBackend_SetGameHeld(false);        // the load resets the core itself
        Result = VirtualCart_Start(kIdlePath);
    }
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
    if (StartIdle() != ESP_OK)
    {
        AudioBackend_SetGameHeld(false);    // no SD card or no room: the cartridge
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
