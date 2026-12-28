// The HOME ROM in the firmware: loads without an SD card, is a valid ROM, and
// leaving a game with a save still needs the card (and keeps the game if not).
#include <assert.h>
#include <stdlib.h>
#include "../../main/virtual_cart.c"
#include "../../main/home_rom.h"

static uint8_t Uploaded[64 * 1024];
static uint32_t UploadedSize;
static bool CardIn, Paused;
static int Mounts, Unmounts, Begins, Ends;
static unsigned Prepares, Starts, Stops;
static sdmmc_card_t Card;

void vTaskDelay(TickType_t t) { (void)t; }
TickType_t xTaskGetTickCount(void) { return 0; }
esp_err_t SDCard_Mount(sdmmc_card_t **pp) { if (!CardIn) return ESP_ERR_NOT_FOUND; ++Mounts; *pp = &Card; return ESP_OK; }
esp_err_t SDCard_Unmount(sdmmc_card_t *p) { assert(p == &Card); ++Unmounts; return ESP_OK; }
esp_err_t CartBulk_Begin(void) { ++Begins; return ESP_OK; }
void CartBulk_End(void) { ++Ends; }
esp_err_t CartBulk_WritePSRAMBlock(uint32_t Address, const uint8_t *pData)
{
    assert(Address == kRomBase + UploadedSize && UploadedSize + kCartBulkBlockSize <= sizeof(Uploaded));
    memcpy(Uploaded + UploadedSize, pData, kCartBulkBlockSize);
    UploadedSize += kCartBulkBlockSize;
    return ESP_OK;
}
esp_err_t CartLink_VirtualCommand(uint8_t Command, uint16_t Config, uint8_t High, CartLinkResponse_t *p)
{
    (void)Config; (void)High;
    static unsigned Flags;
    if (Command == kVirtualCommandPrepare) { ++Prepares; Paused = false; Flags = kVirtualStatusDisableSeen | kVirtualStatusResetAsserted; }
    if (Command == kVirtualCommandStart)   { ++Starts; Flags = 0x1FB; }          // everything but a save pending
    if (Command == kVirtualCommandStop)    { ++Stops; Flags = 0; }
    if (Command == kVirtualCommandQuiesce) Paused = true;
    if (Command == kVirtualCommandResume)  Paused = false;
    const unsigned Now = Paused ? (kVirtualStatusEnabled | kVirtualStatusQuiesced) : Flags;
    memset(p, 0, sizeof(*p));
    p->Count = 4;
    p->Data[0] = (uint8_t)Now;
    p->Data[1] = (uint8_t)(Now >> 8);
    return ESP_OK;
}

static esp_err_t LoadHome(void)
{
    UploadedSize = 0;
    Mounts = Unmounts = Begins = Ends = 0;
    Prepares = Starts = Stops = 0;
    assert(VirtualCart_StartBuiltIn(kHomeRom, sizeof(kHomeRom)) == ESP_OK);
    (void)SetLoadRequested(false);              // the test's task never runs
    const esp_err_t Result = RunLoad(PendingPath);
    assert(Mounts == Unmounts && Begins == Ends);
    return Result;
}

static void PretendGame(bool Battery)
{
    memset(&ActiveInfo, 0, sizeof(ActiveInfo));
    ActiveInfo.Mapper.Kind = kCartMapper_Mbc5;
    ActiveInfo.Mapper.HasBattery = Battery;
    ActiveInfo.RamSize = Battery ? 8192 : 0;
    snprintf(ActiveSavePath, sizeof(ActiveSavePath), "%s", Battery ? "/sdcard/CHROMAGIC/BACKUPS/game.SAV" : "");
    Active = true;
}

int main(void)
{
    // Power-on, no SD card.
    assert(LoadHome() == ESP_OK && Active && Starts == 1 && Mounts == 0);
    assert(UploadedSize == 32 * 1024);
    assert(memcmp(Uploaded, kHomeRom, sizeof(kHomeRom)) == 0);
    for (size_t k = sizeof(kHomeRom); k < UploadedSize; ++k) assert(Uploaded[k] == 0);
    assert(ActiveInfo.RamSize == 0 && ActiveSavePath[0] == '\0' && strcmp(ActiveInfo.Title, "CHROMAGIC") == 0);

    // From a game without a save: no card needed.
    PretendGame(false);
    assert(LoadHome() == ESP_OK && Mounts == 0 && Starts == 1);

    // From a game with a save: the card is used, once.
    CardIn = true;
    PretendGame(true);
    assert(LoadHome() == ESP_OK && Mounts == 1 && Starts == 1 && ActiveSavePath[0] == '\0');

    // ... and with the card pulled out, that game keeps running, untouched.
    CardIn = false;
    PretendGame(true);
    assert(LoadHome() == ESP_ERR_NOT_FOUND && Active && UploadedSize == 0);
    assert(Prepares == 0 && Starts == 0 && Stops == 0 && ActiveSavePath[0] != '\0' && !Paused);

    // A file still needs the card, also right after HOME.
    assert(VirtualCart_Start("Tetris.gb") == ESP_OK && BuiltInStart == NULL);
    (void)SetLoadRequested(false);
    assert(RunLoad(PendingPath) == ESP_ERR_NOT_FOUND);
    assert(VirtualCart_StartBuiltIn(NULL, 512) == ESP_ERR_INVALID_ARG);

    puts("PASS: HOME's ROM is valid and loads without an SD card; games with a save are still saved first");
    return 0;
}
