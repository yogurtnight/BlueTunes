#include "virtual_cart.h"
#include "cart_backup.h"

#include "cart_bulk.h"
#include "cart_link.h"
#include "cart_mapper.h"
#include "cart_rtc.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_console.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "audio_backend.h"
#include "gb_mode.h"
#include "rom_folders.h"
#include "sound_fx.h"
#include "pwrmgr.h"
#include "pc_backup.h"
#include "rom_browser.h"
#include "rom_browser_ui.h"
#include "sd_card.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    kRomBase = 0x020000,
    kSaveBase = 0x420000,
    kMaximumRomSize = 4 * 1024 * 1024,
    kMaximumSaveSize = 128 * 1024,
    kHeaderSize = 0x150,
    kRomBankSize = 16 * 1024,
    kPathSize = 320,
    kLoadTaskStack = 8 * 1024,
    kLoadTaskPriority = 4,
    kVirtualCommandStop = 0,
    kVirtualCommandStart = 1,
    kVirtualCommandStatus = 2,
    kVirtualCommandPrepare = 3,
    kVirtualCommandSaveBlock = 4,
    kVirtualCommandRtcRestoreLow = 5,
    kVirtualCommandRtcRestoreHigh = 6,
    kVirtualCommandRtcSnapshot = 7,
    kVirtualCommandQuiesce = 8,
    kVirtualCommandResume = 9,
    kVirtualCapabilityRtcState = 1 << 7,
    kVirtualStartMbc1m = 0x80,
    kVirtualStatusEnabled = 1 << 0,
    kVirtualStatusInitialized = 1 << 1,
    kVirtualStatusSavePending = 1 << 2,
    kVirtualStatusDisableSeen = 1 << 3,
    kVirtualStatusResetAsserted = 1 << 4,
    kVirtualStatusResetReleased = 1 << 5,
    kVirtualStatusBootRomHigh = 1 << 6,
    kVirtualStatusBootRomExited = 1 << 7,
    kVirtualStatusPostExitFrame = 1 << 8,
    kVirtualStatusQuiesced = 1 << 9,
    kVirtualBootAttempts = 3,
    kVirtualBootPolls = 200,
    kVirtualPreparePolls = 100,
    kSaveTaskStack = 6 * 1024,
    kSaveTaskPriority = 3,
    kSavePollPeriod_ms = 250,
    kRtcPersistPeriod_ms = 60 * 1000,
    kForcedSavePasses = 3,
    kSaveBlockAttempts = 3,
    // Games that use save memory as working memory (Super Mario Land 2) write
    // to it all the time, so a copy made while they run is never consistent.
    // After this many tries PersistBusySave takes over.
    kBusySavePasses = 4,
    kBusySaveInterval_ms = 20 * 1000,       // everything is copied at least this often
    kBusySaveRetry_ms = 2 * 1000,
    // In between the memory is only read, to spot the game saving (NoteLine).
    kWatchPeriod_ms = 1000,
    kWatchSettle_ms = 500,                  // it is saving: look again after this
    kWatchForce_ms = 10 * 1000,             // it never settles: copy it anyway
    kBusyChanges = 3,                       // changes in the last 8 looks: working memory
    kSaveBudget = 6,                        // copies in quick succession; one more every kSaveBudgetRefill_ms
    kSaveBudgetRefill_ms = 8 * 1000,
    kSaveMessage_ms = 1000,                 // SAVING at least this long, then SAVED this long
    kSaveLineSize = 64,
    kRereadCheckPeriod_ms = 5000,
    kRtcStateSize = 4,
};

typedef struct {
    CartMapperInfo_t Mapper;
    uint32_t RomSize;
    uint32_t MappedRomSize;
    uint32_t RamSize;
    uint16_t GlobalChecksum;
    uint16_t Configuration;
    uint8_t ConfigurationHigh;
    uint8_t MapperSelect;
    bool Mbc1m;
    bool GbMode;            // GAME BOY MODE (gb_mode.h): load a patched copy of bank 0
    char Title[17];
} VirtualCartInfo_t;

static const char *TAG = "VirtualCart";
static const char *RomDirectory = "/sdcard/CHROMAGIC/BACKUPS/";
static portMUX_TYPE StateLock = portMUX_INITIALIZER_UNLOCKED;
static bool Running;
static bool LoadRequested;
static bool Active;
static bool ActiveSavePending;
static VirtualCartInfo_t ActiveInfo;
static char ActiveSavePath[kPathSize];
static char ActiveRtcPath[kPathSize];
static uint32_t ActiveRtcPersistedState;
static bool ActiveRtcPersistedValid;
static bool ActiveRtcSupported;
static TickType_t ActiveRtcLastCheck;
static char PendingPath[kPathSize];
static const uint8_t *BuiltInStart;     // VirtualCart_StartBuiltIn; NULL: a file, PendingPath
static size_t BuiltInSize;
static DRAM_ATTR uint8_t TransferBuffer[kCartBulkBlockSize];
static uint16_t SaveSequence;
static uint8_t BusyPasses;              // copies in a row the game wrote into
// Busy games: what each line of save memory looked like last time, and in which
// of the last 8 looks it had changed.
static uint32_t *LineChecks;
static uint8_t *LineHistory;            // same allocation, behind LineChecks
static bool LinesKnown;                 // LineChecks is filled in
static bool GameSavePending;            // the game saved and it is not in the file yet
static TickType_t GameSaveSince;
static TickType_t NextWatchAt;
static TickType_t NextSaveAt;           // the regular copy
static uint8_t SaveBudget;
static TickType_t SaveBudgetAt;
static SaveMessage_t SaveMessage;
static TickType_t SaveMessageSince;

// Where a busy game keeps its real saves, if known: only a change there is the
// game saving. Lines of kSaveLineSize bytes.
typedef struct {
    const char *pTitle;
    uint32_t RamSize;
    uint16_t FirstLine;
    uint16_t LastLine;
} SaveArea_t;
static const SaveArea_t kSaveAreas[] = {
    // Super Mario Land 2: the three files are at $A040, $A090 and $A0E0 (each
    // with a checksum and 12 34 56 78). $A100 on is the sprite list, level data etc.
    { "MARIOLAND2", 8 * 1024, 1, 3 },
};
static const SaveArea_t *ActiveSaveArea;
static uint8_t RereadCount;             // FPGA 18.43+: memory blocks read again
static bool RereadKnown;
static TickType_t RereadCheckedAt;

static const uint8_t NintendoLogo[48] = {
    0xce, 0xed, 0x66, 0x66, 0xcc, 0x0d, 0x00, 0x0b,
    0x03, 0x73, 0x00, 0x83, 0x00, 0x0c, 0x00, 0x0d,
    0x00, 0x08, 0x11, 0x1f, 0x88, 0x89, 0x00, 0x0e,
    0xdc, 0xcc, 0x6e, 0xe6, 0xdd, 0xdd, 0xd9, 0x99,
    0xbb, 0xbb, 0x67, 0x63, 0x6e, 0x0e, 0xec, 0xcc,
    0xdd, 0xdc, 0x99, 0x9f, 0xbb, 0xb9, 0x33, 0x3e,
};

_Static_assert(kCartMapper_RomOnly == 0 && kCartMapper_Mbc1 == 1 &&
               kCartMapper_Mbc2 == 2 && kCartMapper_Mbc3 == 3 &&
               kCartMapper_Mbc5 == 4 && kCartMapper_Huc1 == 5,
               "FPGA and MCU mapper selectors must agree");

static bool SetRunning(bool Value)
{
    bool Changed = false;
    portENTER_CRITICAL(&StateLock);
    if (Running != Value && (!Value || !LoadRequested))
    {
        Running = Value;
        Changed = true;
    }
    portEXIT_CRITICAL(&StateLock);
    return Changed;
}

static bool SetLoadRequested(bool Value)
{
    portENTER_CRITICAL(&StateLock);
    const bool Changed = LoadRequested != Value;
    LoadRequested = Value;
    portEXIT_CRITICAL(&StateLock);
    return Changed;
}

static bool BeginRequestedLoad(void)
{
    portENTER_CRITICAL(&StateLock);
    const bool Available = LoadRequested && !Running;
    if (Available) Running = true;
    portEXIT_CRITICAL(&StateLock);
    return Available;
}

bool VirtualCart_IsBusy(void)
{
    portENTER_CRITICAL(&StateLock);
    const bool Busy = Running || LoadRequested;
    portEXIT_CRITICAL(&StateLock);
    return Busy;
}

static void SetActive(bool Value)
{
    bool Changed;
    portENTER_CRITICAL(&StateLock);
    Changed = Active != Value;
    Active = Value;
    portEXIT_CRITICAL(&StateLock);

    if (Changed)
    {
        if (Value)
        {
            PwrMgr_InhibitSleep();
        }
        else
        {
            PwrMgr_AllowSleep();
        }
    }
}

bool VirtualCart_IsActive(void)
{
    bool Value;
    portENTER_CRITICAL(&StateLock);
    Value = Active;
    portEXIT_CRITICAL(&StateLock);
    return Value;
}

static esp_err_t ResolvePath(const char *pInput, char Output[kPathSize])
{
    if (pInput == NULL || pInput[0] == '\0')
    {
        return ESP_ERR_INVALID_ARG;
    }
    const int Length = pInput[0] == '/'
        ? snprintf(Output, kPathSize, "%s", pInput)
        : snprintf(Output, kPathSize, "%s%s", RomDirectory, pInput);
    if (Length < 0 || Length >= kPathSize)
    {
        return ESP_ERR_INVALID_SIZE;
    }

    const char *pSlash = strrchr(Output, '/');
    const char *pDot = strrchr(Output, '.');
    if (pDot == NULL || (pSlash != NULL && pDot < pSlash) ||
        (strcasecmp(pDot, ".gb") != 0 && strcasecmp(pDot, ".gbc") != 0))
    {
        return ESP_ERR_NOT_SUPPORTED;
    }
    return ESP_OK;
}

static esp_err_t DecodeRomSize(uint8_t Code, uint32_t *pSize)
{
    if (Code <= 8)
    {
        *pSize = 32u * 1024u << Code;
        return ESP_OK;
    }
    if (Code >= 0x52 && Code <= 0x54)
    {
        static const uint8_t Banks[] = {72, 80, 96};
        *pSize = (uint32_t)Banks[Code - 0x52] * kRomBankSize;
        return ESP_OK;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

static esp_err_t ResolveGeometry(const CartMapperInfo_t *pMapper,
                                 uint8_t RomCode, uint8_t RamCode,
                                 uint32_t RomSize, uint32_t *pRamSize)
{
    static const uint32_t RamSizes[] = {
        0, 2u * 1024u, 8u * 1024u, 32u * 1024u,
        128u * 1024u, 64u * 1024u,
    };
    if (RamCode >= sizeof(RamSizes) / sizeof(RamSizes[0]) ||
        RomSize > kMaximumRomSize)
    {
        return ESP_ERR_NOT_SUPPORTED;
    }

    uint32_t MaximumRom;
    uint32_t MaximumRam;
    switch (pMapper->Kind)
    {
        case kCartMapper_RomOnly:
            MaximumRom = 32u * 1024u;
            MaximumRam = 8u * 1024u;
            break;
        case kCartMapper_Mbc1:
            MaximumRom = 2u * 1024u * 1024u;
            MaximumRam = 32u * 1024u;
            break;
        case kCartMapper_Mbc2:
            MaximumRom = 256u * 1024u;
            MaximumRam = 512u;
            break;
        case kCartMapper_Mbc3:
            MaximumRom = (RomCode == 7 || RamCode == 5)
                ? 4u * 1024u * 1024u : 2u * 1024u * 1024u;
            MaximumRam = (RomCode == 7 || RamCode == 5)
                ? 64u * 1024u : 32u * 1024u;
            break;
        case kCartMapper_Mbc5:
            MaximumRom = kMaximumRomSize;
            MaximumRam = pMapper->HasRumble
                ? 64u * 1024u : 128u * 1024u;
            break;
        case kCartMapper_Huc1:
            MaximumRom = 1024u * 1024u;
            MaximumRam = 32u * 1024u;
            break;
        default:
            return ESP_ERR_NOT_SUPPORTED;
    }
    if (RomSize > MaximumRom)
    {
        return ESP_ERR_NOT_SUPPORTED;
    }

    uint32_t RamSize = 0;
    if (pMapper->Kind == kCartMapper_Mbc2)
    {
        RamSize = 512;
    }
    else if (pMapper->HasRam)
    {
        RamSize = RamSizes[RamCode];
        if (RamSize == 0 || RamSize > MaximumRam)
        {
            return ESP_ERR_NOT_SUPPORTED;
        }
    }
    *pRamSize = RamSize;
    return ESP_OK;
}

static uint8_t RamMask(uint32_t RamSize)
{
    switch (RamSize)
    {
        case 2u * 1024u: return 1;
        case 32u * 1024u: return 3;
        case 64u * 1024u: return 7;
        case 128u * 1024u: return 15;
        default: return 0;
    }
}

static void ReadTitle(const uint8_t Header[kHeaderSize], char Title[17])
{
    const size_t Maximum = (Header[0x143] & 0x80) != 0 ? 15 : 16;
    size_t Length = 0;
    while (Length < Maximum)
    {
        const uint8_t Character = Header[0x134 + Length];
        if (Character < 0x20 || Character > 0x7e)
        {
            break;
        }
        Title[Length++] = (char)Character;
    }
    Title[Length] = '\0';
    if (Length == 0)
    {
        memcpy(Title, "UNTITLED", 9);
    }
}

// The next part of the ROM file, or this part of the built-in ROM (pRom NULL).
static bool ReadRom(FILE *pRom, uint32_t Offset, uint8_t *pOut, size_t Size)
{
    if (pRom != NULL) return fread(pOut, Size, 1, pRom) == 1;
    memset(pOut, 0, Size);
    if (Offset < BuiltInSize)
    {
        const size_t Left = BuiltInSize - Offset;
        memcpy(pOut, BuiltInStart + Offset, Left < Size ? Left : Size);
    }
    return true;
}

static esp_err_t DecodeHeader(FILE *pRom, VirtualCartInfo_t *pInfo)
{
    uint8_t Header[kHeaderSize];
    if ((pRom != NULL && fseek(pRom, 0, SEEK_SET) != 0) ||
        !ReadRom(pRom, 0, Header, sizeof(Header)) ||
        memcmp(&Header[0x104], NintendoLogo, sizeof(NintendoLogo)) != 0)
    {
        return ESP_ERR_INVALID_RESPONSE;
    }

    uint8_t HeaderChecksum = 0;
    for (size_t i = 0x134; i <= 0x14c; ++i)
    {
        HeaderChecksum = (uint8_t)(HeaderChecksum - Header[i] - 1);
    }
    if (HeaderChecksum != Header[0x14d])
    {
        return ESP_ERR_INVALID_CRC;
    }
    if (!CartMapper_Decode(Header[0x147], &pInfo->Mapper))
    {
        return ESP_ERR_NOT_SUPPORTED;
    }

    ESP_RETURN_ON_ERROR(DecodeRomSize(Header[0x148], &pInfo->RomSize),
                        TAG, "unsupported ROM size code");
    ESP_RETURN_ON_ERROR(ResolveGeometry(&pInfo->Mapper, Header[0x148],
                                        Header[0x149], pInfo->RomSize,
                                        &pInfo->RamSize),
                        TAG, "unsupported mapper geometry");
    if (pRom != NULL &&
        (fseek(pRom, 0, SEEK_END) != 0 || ftell(pRom) != (long)pInfo->RomSize))
    {
        return ESP_ERR_INVALID_SIZE;
    }

    pInfo->GlobalChecksum = ((uint16_t)Header[0x14e] << 8) | Header[0x14f];
    pInfo->MapperSelect = (uint8_t)pInfo->Mapper.Kind;
    pInfo->MappedRomSize = 32u * 1024u;
    while (pInfo->MappedRomSize < pInfo->RomSize) pInfo->MappedRomSize <<= 1;
    const uint16_t RomMask = (uint16_t)(pInfo->MappedRomSize / kRomBankSize - 1);
    pInfo->Configuration = pInfo->MapperSelect |
        ((uint16_t)pInfo->Mapper.Type << 3) | ((RomMask & 0x1f) << 11);
    pInfo->ConfigurationHigh = (uint8_t)((RomMask >> 5) & 0x0f) |
        (uint8_t)(RamMask(pInfo->RamSize) << 4);
    ReadTitle(Header, pInfo->Title);

    pInfo->Mbc1m = false;
    if (pRom == NULL) return pInfo->RamSize == 0 ? ESP_OK : ESP_ERR_NOT_SUPPORTED;
    if (pInfo->Mapper.Kind == kCartMapper_Mbc1 &&
        pInfo->RomSize >= 0x40114u && fseek(pRom, 0x40104, SEEK_SET) == 0)
    {
        uint8_t Candidate[16];
        pInfo->Mbc1m = fread(Candidate, sizeof(Candidate), 1, pRom) == 1 &&
            memcmp(Candidate, NintendoLogo, sizeof(Candidate)) == 0;
    }
    return fseek(pRom, 0, SEEK_SET) == 0 ? ESP_OK : ESP_FAIL;
}

static esp_err_t VirtualCommandRaw(uint8_t Command, uint16_t Configuration,
                                   uint8_t ConfigurationHigh,
                                   CartLinkResponse_t *pResponse)
{
    const esp_err_t Result = CartLink_VirtualCommand(
        Command, Configuration, ConfigurationHigh, pResponse);
    if (Result != ESP_OK)
    {
        return Result;
    }
    return pResponse->Status == 0 && pResponse->Count == 4
        ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

static esp_err_t VirtualCommand(uint8_t Command,
                                const VirtualCartInfo_t *pInfo,
                                CartLinkResponse_t *pResponse)
{
    return VirtualCommandRaw(
        Command, pInfo != NULL ? pInfo->Configuration : 0,
        pInfo != NULL ? pInfo->ConfigurationHigh : 0, pResponse);
}

// The game's own checksum is wrong. A Game Boy doesn't check it, and many
// modified games have a wrong one, so what counts is that the card was read
// correctly: the file is the same when it's read again.
static esp_err_t ReadAgain(FILE *pRom, uint32_t Size, uint32_t Expected)
{
    if (pRom == NULL) return ESP_ERR_INVALID_CRC;
    if (fseek(pRom, 0, SEEK_SET) != 0) return ESP_FAIL;
    uint32_t Crc = 0;
    for (uint32_t Offset = 0; Offset < Size; Offset += sizeof(TransferBuffer))
    {
        if (!ReadRom(pRom, Offset, TransferBuffer, sizeof(TransferBuffer))) return ESP_FAIL;
        Crc = esp_rom_crc32_le(Crc, TransferBuffer, sizeof(TransferBuffer));
        if ((Offset & 0x3ffff) == 0) vTaskDelay(1);
    }
    printf("VIRTUAL_CART_CHECKSUM wrong in the game, read again: %s\n", Crc == Expected ? "same" : "different");
    return Crc == Expected ? ESP_OK : ESP_ERR_INVALID_CRC;
}

static esp_err_t UploadRom(FILE *pRom, const VirtualCartInfo_t *pInfo)
{
    uint32_t Sum = 0, Crc = 0;
    const uint32_t Total = pInfo->MappedRomSize + pInfo->RamSize;
    for (uint32_t Offset = 0; Offset < pInfo->MappedRomSize;
         Offset += sizeof(TransferBuffer))
    {
        if (Offset < pInfo->RomSize)
        {
            if (!ReadRom(pRom, Offset, TransferBuffer, sizeof(TransferBuffer)))
                return ESP_FAIL;
            Crc = esp_rom_crc32_le(Crc, TransferBuffer, sizeof(TransferBuffer));
        }
        else
        {
            memset(TransferBuffer, 0xff, sizeof(TransferBuffer));
        }
        for (size_t i = 0; i < sizeof(TransferBuffer); ++i)
        {
            const uint32_t Address = Offset + i;
            if (Address < pInfo->RomSize && Address != 0x14e && Address != 0x14f)
            {
                Sum += TransferBuffer[i];
            }
        }
        if (Offset == 0 && pInfo->GbMode)
        {
            // After the checksum above: it's the file's, not the copy's.
            const GbPatch_t Patch = GbMode_Patch(TransferBuffer, sizeof(TransferBuffer));
            printf("VIRTUAL_CART_GB_MODE %s\n", Patch == kGbPatch_Ok ? "on"
                   : Patch == kGbPatch_NotColor ? "skipped (already a Game Boy game)"
                   : "skipped (unusual start code)");
        }
        ESP_RETURN_ON_ERROR(CartBulk_WritePSRAMBlock(kRomBase + Offset,
                                                     TransferBuffer),
                            TAG, "ROM QSPI upload");
        RomBrowserUI_SetProgress(Offset + sizeof(TransferBuffer), Total);
        if ((Offset & ((512u * 1024u) - 1u)) == 0)
        {
            printf("VIRTUAL_CART_PROGRESS loaded=%lu total=%lu\n",
                   (unsigned long)(Offset + sizeof(TransferBuffer)),
                   (unsigned long)pInfo->MappedRomSize);
        }
    }
    return (uint16_t)Sum == pInfo->GlobalChecksum
        ? ESP_OK : ReadAgain(pRom, pInfo->RomSize, Crc);
}

static esp_err_t MakeCompanionPath(const char *pRomPath,
                                   const char Extension[5],
                                   char Output[kPathSize])
{
    const int Length = snprintf(Output, kPathSize, "%s", pRomPath);
    if (Length < 0 || Length >= kPathSize)
    {
        return ESP_ERR_INVALID_SIZE;
    }
    char *pDot = strrchr(Output, '.');
    if (pDot == NULL || (size_t)(pDot - Output) + 5 > kPathSize)
    {
        return ESP_ERR_INVALID_ARG;
    }
    memcpy(pDot, Extension, 5);
    return ESP_OK;
}

static esp_err_t MakeSavePath(const char *pRomPath, bool Lowercase,
                              char SavePath[kPathSize])
{
    return MakeCompanionPath(pRomPath, Lowercase ? ".sav" : ".SAV",
                             SavePath);
}

static esp_err_t MakeRtcPath(const char *pRomPath, bool Lowercase,
                             char RtcPath[kPathSize])
{
    return MakeCompanionPath(pRomPath, Lowercase ? ".rtc" : ".RTC",
                             RtcPath);
}

static esp_err_t MakeSidecarPath(const char *pPath, const char *pSuffix,
                                 char Output[kPathSize]);

static esp_err_t ReadRtcFile(const char *pPath, uint32_t *pState)
{
    FILE *pRtc = fopen(pPath, "rb");
    if (pRtc == NULL)
    {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }

    uint8_t Encoded[kRtcStateSize];
    esp_err_t Result = ESP_OK;
    if (fseek(pRtc, 0, SEEK_END) != 0 ||
        ftell(pRtc) != kRtcStateSize ||
        fseek(pRtc, 0, SEEK_SET) != 0 ||
        fread(Encoded, sizeof(Encoded), 1, pRtc) != 1)
    {
        Result = ESP_ERR_INVALID_SIZE;
    }
    if (fclose(pRtc) != 0 && Result == ESP_OK)
    {
        Result = ESP_FAIL;
    }
    if (Result != ESP_OK)
    {
        return Result;
    }

    const uint32_t State = (uint32_t)Encoded[0] |
        ((uint32_t)Encoded[1] << 8) |
        ((uint32_t)Encoded[2] << 16) |
        ((uint32_t)Encoded[3] << 24);
    if (!CartRtc_IsStateValid(State))
    {
        return ESP_ERR_INVALID_RESPONSE;
    }
    *pState = State;
    return ESP_OK;
}

static esp_err_t TryRtcFile(const char *pFinal, uint32_t *pState,
                            bool *pPresent, bool *pInvalid)
{
    *pPresent = false;
    *pInvalid = false;

    char Old[kPathSize];
    ESP_RETURN_ON_ERROR(MakeSidecarPath(pFinal, ".old", Old), TAG,
                        "RTC recovery path");

    const esp_err_t FinalResult = ReadRtcFile(pFinal, pState);
    if (FinalResult == ESP_OK)
    {
        *pPresent = true;
        if (unlink(Old) != 0 && errno != ENOENT)
        {
            printf("VIRTUAL_CART_RTC cleanup=deferred path=%s\n", Old);
        }
        return ESP_OK;
    }
    if (FinalResult != ESP_ERR_NOT_FOUND &&
        FinalResult != ESP_ERR_INVALID_SIZE &&
        FinalResult != ESP_ERR_INVALID_RESPONSE)
    {
        return FinalResult;
    }

    uint32_t OldState = 0;
    const esp_err_t OldResult = ReadRtcFile(Old, &OldState);
    if (OldResult == ESP_OK)
    {
        if (FinalResult != ESP_ERR_NOT_FOUND && unlink(pFinal) != 0)
        {
            return ESP_FAIL;
        }
        if (rename(Old, pFinal) != 0)
        {
            return ESP_FAIL;
        }
        *pState = OldState;
        *pPresent = true;
        printf("VIRTUAL_CART_RTC recovered=%s\n", pFinal);
        return ESP_OK;
    }
    if (OldResult != ESP_ERR_NOT_FOUND &&
        OldResult != ESP_ERR_INVALID_SIZE &&
        OldResult != ESP_ERR_INVALID_RESPONSE)
    {
        return OldResult;
    }

    *pInvalid = FinalResult != ESP_ERR_NOT_FOUND ||
                OldResult != ESP_ERR_NOT_FOUND;
    return ESP_OK;
}

static esp_err_t MakeSidecarPath(const char *pPath, const char *pSuffix,
                                 char Output[kPathSize])
{
    const int Length = snprintf(Output, kPathSize, "%s%s", pPath, pSuffix);
    return Length >= 0 && Length < kPathSize
        ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

static esp_err_t RecoverSavePublish(const char *pFinal)
{
    char Old[kPathSize];
    ESP_RETURN_ON_ERROR(MakeSidecarPath(pFinal, ".old", Old), TAG,
                        "save recovery path");

    struct stat Stat;
    if (stat(Old, &Stat) != 0)
    {
        return errno == ENOENT ? ESP_OK : ESP_FAIL;
    }
    if (stat(pFinal, &Stat) == 0)
    {
        return unlink(Old) == 0 ? ESP_OK : ESP_FAIL;
    }
    if (errno != ENOENT)
    {
        return ESP_FAIL;
    }
    return rename(Old, pFinal) == 0 ? ESP_OK : ESP_FAIL;
}

static esp_err_t FinishSaveFile(FILE **ppFile)
{
    if (ppFile == NULL || *ppFile == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }
    FILE *pFile = *ppFile;
    esp_err_t Result = ESP_OK;
    if (fflush(pFile) != 0 || fsync(fileno(pFile)) != 0)
    {
        Result = ESP_FAIL;
    }
    if (fclose(pFile) != 0)
    {
        Result = ESP_FAIL;
    }
    *ppFile = NULL;
    return Result;
}

static esp_err_t PublishSaveTemp(const char *pFinal, const char *pTemp,
                                 uint32_t ExpectedSize)
{
    char Old[kPathSize];
    ESP_RETURN_ON_ERROR(MakeSidecarPath(pFinal, ".old", Old), TAG,
                        "save old path");
    ESP_RETURN_ON_ERROR(RecoverSavePublish(pFinal), TAG,
                        "recover prior save publication");

    bool Staged = false;
    struct stat Stat;
    if (stat(pFinal, &Stat) == 0)
    {
        if (rename(pFinal, Old) != 0)
        {
            return ESP_FAIL;
        }
        Staged = true;
    }
    else if (errno != ENOENT)
    {
        return ESP_FAIL;
    }

    if (rename(pTemp, pFinal) != 0)
    {
        if (Staged) (void)rename(Old, pFinal);
        return ESP_FAIL;
    }
    if (stat(pFinal, &Stat) != 0 || Stat.st_size != (off_t)ExpectedSize)
    {
        (void)unlink(pFinal);
        if (Staged) (void)rename(Old, pFinal);
        return ESP_ERR_INVALID_SIZE;
    }
    if (Staged && unlink(Old) != 0)
    {
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t LoadRtcState(const char *pRomPath,
                              const VirtualCartInfo_t *pInfo,
                              char SelectedPath[kPathSize],
                              uint32_t *pState, bool *pPresent)
{
    if (SelectedPath == NULL || pState == NULL || pPresent == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }
    SelectedPath[0] = '\0';
    *pState = 0;
    *pPresent = false;
    if (!pInfo->Mapper.HasRtc)
    {
        return ESP_OK;
    }

    char UpperPath[kPathSize];
    char LowerPath[kPathSize];
    ESP_RETURN_ON_ERROR(MakeRtcPath(pRomPath, false, UpperPath), TAG,
                        "RTC path");
    ESP_RETURN_ON_ERROR(MakeRtcPath(pRomPath, true, LowerPath), TAG,
                        "RTC path");

    bool UpperPresent = false;
    bool UpperInvalid = false;
    ESP_RETURN_ON_ERROR(TryRtcFile(UpperPath, pState, &UpperPresent,
                                   &UpperInvalid),
                        TAG, "read uppercase RTC");
    if (UpperPresent)
    {
        (void)snprintf(SelectedPath, kPathSize, "%s", UpperPath);
        *pPresent = true;
        printf("VIRTUAL_CART_RTC source=%s state=%08lx\n", UpperPath,
               (unsigned long)*pState);
        return ESP_OK;
    }

    bool LowerPresent = false;
    bool LowerInvalid = false;
    ESP_RETURN_ON_ERROR(TryRtcFile(LowerPath, pState, &LowerPresent,
                                   &LowerInvalid),
                        TAG, "read lowercase RTC");
    if (LowerPresent)
    {
        (void)snprintf(SelectedPath, kPathSize, "%s", LowerPath);
        *pPresent = true;
        printf("VIRTUAL_CART_RTC source=%s state=%08lx\n", LowerPath,
               (unsigned long)*pState);
        return ESP_OK;
    }

    const char *pSelected = UpperInvalid ? UpperPath :
                            LowerInvalid ? LowerPath : UpperPath;
    (void)snprintf(SelectedPath, kPathSize, "%s", pSelected);
    *pState = 0;
    if (UpperInvalid || LowerInvalid)
    {
        printf("VIRTUAL_CART_RTC source=invalid-reset path=%s state=00000000\n",
               pSelected);
    }
    else
    {
        printf("VIRTUAL_CART_RTC source=new state=00000000\n");
    }
    return ESP_OK;
}

static esp_err_t RestoreRtcState(const VirtualCartInfo_t *pInfo,
                                 uint32_t State, bool RtcSupported)
{
    if (!pInfo->Mapper.HasRtc || !RtcSupported)
    {
        return ESP_OK;
    }
    if (!CartRtc_IsStateValid(State))
    {
        return ESP_ERR_INVALID_ARG;
    }

    CartLinkResponse_t Response = {0};
    ESP_RETURN_ON_ERROR(
        VirtualCommandRaw(kVirtualCommandRtcRestoreLow,
                          (uint16_t)State, 0, &Response),
        TAG, "restore RTC low word");
    return VirtualCommandRaw(kVirtualCommandRtcRestoreHigh,
                             (uint16_t)(State >> 16), 0, &Response);
}

static esp_err_t QueryRtcState(uint32_t *pState)
{
    if (pState == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }
    CartLinkResponse_t Response = {0};
    ESP_RETURN_ON_ERROR(
        VirtualCommandRaw(kVirtualCommandRtcSnapshot, 0, 0, &Response),
        TAG, "snapshot RTC");
    const uint32_t State = (uint32_t)Response.Data[0] |
        ((uint32_t)Response.Data[1] << 8) |
        ((uint32_t)Response.Data[2] << 16) |
        ((uint32_t)Response.Data[3] << 24);
    if (!CartRtc_IsStateValid(State))
    {
        return ESP_ERR_INVALID_RESPONSE;
    }
    *pState = State;
    return ESP_OK;
}

static esp_err_t PersistActiveRtc(void)
{
    if (!Active || !ActiveInfo.Mapper.HasRtc || !ActiveRtcSupported ||
        ActiveRtcPath[0] == '\0')
    {
        return ESP_OK;
    }

    uint32_t State;
    ESP_RETURN_ON_ERROR(QueryRtcState(&State), TAG, "read active RTC");
    ActiveRtcLastCheck = xTaskGetTickCount();
    if (ActiveRtcPersistedValid && State == ActiveRtcPersistedState)
    {
        return ESP_OK;
    }

    char Temp[kPathSize];
    ESP_RETURN_ON_ERROR(MakeSidecarPath(ActiveRtcPath, ".tmp", Temp), TAG,
                        "RTC temporary path");
    ESP_RETURN_ON_ERROR(RecoverSavePublish(ActiveRtcPath), TAG,
                        "recover RTC publication");
    if (unlink(Temp) != 0 && errno != ENOENT)
    {
        return ESP_FAIL;
    }

    FILE *pRtc = fopen(Temp, "wb");
    if (pRtc == NULL)
    {
        return ESP_FAIL;
    }
    if (setvbuf(pRtc, NULL, _IONBF, 0) != 0)
    {
        (void)fclose(pRtc);
        (void)unlink(Temp);
        return ESP_FAIL;
    }
    const uint8_t Encoded[kRtcStateSize] = {
        (uint8_t)State,
        (uint8_t)(State >> 8),
        (uint8_t)(State >> 16),
        (uint8_t)(State >> 24),
    };
    esp_err_t Result = fwrite(Encoded, sizeof(Encoded), 1, pRtc) == 1
        ? ESP_OK : ESP_FAIL;
    if (Result == ESP_OK)
    {
        Result = FinishSaveFile(&pRtc);
    }
    else
    {
        (void)fclose(pRtc);
        pRtc = NULL;
    }
    if (Result == ESP_OK)
    {
        Result = PublishSaveTemp(ActiveRtcPath, Temp, kRtcStateSize);
    }
    if (Result != ESP_OK)
    {
        (void)unlink(Temp);
        return Result;
    }

    ActiveRtcPersistedState = State;
    ActiveRtcPersistedValid = true;
    printf("VIRTUAL_CART_RTC=PASS path=%s state=%08lx\n", ActiveRtcPath,
           (unsigned long)State);
    return ESP_OK;
}

static esp_err_t UploadSave(const char *pRomPath,
                            const VirtualCartInfo_t *pInfo,
                            char SelectedPath[kPathSize])
{
    SelectedPath[0] = '\0';
    if (pInfo->RamSize == 0)
    {
        return ESP_OK;
    }

    char SavePath[kPathSize] = {0};
    FILE *pSave = NULL;
    if (pInfo->Mapper.HasBattery)
    {
        ESP_RETURN_ON_ERROR(MakeSavePath(pRomPath, false, SavePath), TAG,
                            "save path");
        ESP_RETURN_ON_ERROR(RecoverSavePublish(SavePath), TAG,
                            "recover uppercase save");
        pSave = fopen(SavePath, "rb");
        if (pSave == NULL && errno == ENOENT)
        {
            ESP_RETURN_ON_ERROR(MakeSavePath(pRomPath, true, SavePath), TAG,
                                "save path");
            ESP_RETURN_ON_ERROR(RecoverSavePublish(SavePath), TAG,
                                "recover lowercase save");
            pSave = fopen(SavePath, "rb");
        }
    }

    if (pSave != NULL)
    {
        if (fseek(pSave, 0, SEEK_END) != 0 ||
            ftell(pSave) != (long)pInfo->RamSize ||
            fseek(pSave, 0, SEEK_SET) != 0)
        {
            fclose(pSave);
            return ESP_ERR_INVALID_SIZE;
        }
        printf("VIRTUAL_CART_SAVE source=%s bytes=%lu\n", SavePath,
               (unsigned long)pInfo->RamSize);
    }
    else if (pInfo->Mapper.HasBattery && errno != ENOENT)
    {
        return ESP_FAIL;
    }
    else if (pInfo->Mapper.HasBattery)
    {
        printf("VIRTUAL_CART_SAVE source=new bytes=%lu\n",
               (unsigned long)pInfo->RamSize);
    }
    else
    {
        printf("VIRTUAL_CART_SAVE source=volatile bytes=%lu\n",
               (unsigned long)pInfo->RamSize);
    }

    if (pInfo->Mapper.HasBattery)
    {
        (void)snprintf(SelectedPath, kPathSize, "%s", SavePath);
    }

    esp_err_t Result = ESP_OK;
    for (uint32_t Offset = 0; Offset < pInfo->RamSize;
         Offset += sizeof(TransferBuffer))
    {
        memset(TransferBuffer, 0xff, sizeof(TransferBuffer));
        if (pSave != NULL && Offset < pInfo->RamSize)
        {
            const size_t Remaining = pInfo->RamSize - Offset;
            const size_t Count = Remaining < sizeof(TransferBuffer)
                ? Remaining : sizeof(TransferBuffer);
            if (fread(TransferBuffer, Count, 1, pSave) != 1)
            {
                Result = ESP_FAIL;
                break;
            }
        }
        Result = CartBulk_WritePSRAMBlock(kSaveBase + Offset,
                                          TransferBuffer);
        if (Result != ESP_OK)
        {
            break;
        }
        const uint32_t SaveComplete =
            (Offset + sizeof(TransferBuffer) < pInfo->RamSize)
                ? Offset + sizeof(TransferBuffer) : pInfo->RamSize;
        RomBrowserUI_SetProgress(pInfo->MappedRomSize + SaveComplete,
                                 pInfo->MappedRomSize + pInfo->RamSize);
    }
    if (pSave != NULL && fclose(pSave) != 0 && Result == ESP_OK)
    {
        Result = ESP_FAIL;
    }
    return Result;
}

static esp_err_t QueryVirtualSaveDirty(bool *pDirty)
{
    if (pDirty == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }
    CartLinkResponse_t Response = {0};
    ESP_RETURN_ON_ERROR(VirtualCommand(kVirtualCommandStatus, NULL,
                                       &Response),
                        TAG, "virtual save status");
    *pDirty = (Response.Data[0] & kVirtualStatusSavePending) != 0;
    return ESP_OK;
}

// One block of save memory into TransferBuffer. The request is never repeated
// under the same number: if the answer got lost the FPGA may be working on it
// already, and a second one would let an older copy pass for the new one.
static esp_err_t ReadSaveBlock(uint8_t Block)
{
    esp_err_t Result = ESP_ERR_TIMEOUT;
    for (unsigned Attempt = 0;
         Attempt < kSaveBlockAttempts && Result == ESP_ERR_TIMEOUT; ++Attempt)
    {
        ++SaveSequence;
        if (SaveSequence == 0) ++SaveSequence;

        CartLinkResponse_t Response = {0};
        Result = CartLink_VirtualCommandOnce(kVirtualCommandSaveBlock,
                                             SaveSequence, Block, &Response);
        if (Result == ESP_OK && (Response.Status != 0 || Response.Count != 4))
        {
            Result = ESP_ERR_INVALID_RESPONSE;
        }
    }
    if (Result == ESP_OK)
    {
        Result = CartBulk_ReadVirtualBlock(SaveSequence, TransferBuffer);
    }
    if (Result == ESP_OK && ActiveInfo.Mapper.Kind == kCartMapper_Mbc2)
    {
        for (size_t i = 0; i < sizeof(TransferBuffer); ++i)
        {
            TransferBuffer[i] |= 0xf0;
        }
    }
    return Result;
}

static size_t SaveBlockBytes(uint32_t Offset)
{
    const size_t Remaining = ActiveInfo.RamSize - Offset;
    return Remaining < sizeof(TransferBuffer) ? Remaining : sizeof(TransferBuffer);
}

// ESP_ERR_NOT_FINISHED: the game wrote to its save memory during the copy.
static esp_err_t CheckSaveUntouched(void)
{
    bool Dirty = false;
    const esp_err_t Result = QueryVirtualSaveDirty(&Dirty);
    return Result == ESP_OK && Dirty ? ESP_ERR_NOT_FINISHED : Result;
}

static uint32_t SaveLineCheck(size_t InBlock)
{
    return esp_rom_crc32_le(0, TransferBuffer + InBlock, kSaveLineSize);
}

// Writes down what a line looks like now. True if that is the game saving: the
// line changed, and it is not working memory. With Relaxed (the game does not
// come to rest) any line that changed lately counts as working memory.
static bool NoteLine(uint32_t Line, uint32_t Check, bool Relaxed)
{
    const uint8_t Before = LineHistory[Line];
    if (LineChecks[Line] == Check)
    {
        LineHistory[Line] = (uint8_t)(Before << 1);
        return false;
    }
    LineChecks[Line] = Check;
    LineHistory[Line] = (uint8_t)((Before << 1) | 1u);
    if (ActiveSaveArea != NULL)
    {
        return Line >= ActiveSaveArea->FirstLine && Line <= ActiveSaveArea->LastLine;
    }
    return Relaxed ? Before == 0
                   : __builtin_popcount(LineHistory[Line]) < kBusyChanges;
}

// Reads the save memory again and compares it with the copy just made. Working
// memory may differ. If anything else does, the game may have been in the
// middle of saving: ESP_ERR_NOT_FINISHED.
static esp_err_t CheckBusyCopy(bool Relaxed, unsigned *pChanged)
{
    unsigned New = 0;
    *pChanged = 0;
    for (uint32_t Offset = 0; Offset < ActiveInfo.RamSize;
         Offset += sizeof(TransferBuffer))
    {
        ESP_RETURN_ON_ERROR(
            ReadSaveBlock((uint8_t)(Offset / sizeof(TransferBuffer))), TAG,
            "read save again");
        const size_t Count = SaveBlockBytes(Offset);
        for (size_t i = 0; i < Count; i += kSaveLineSize)
        {
            const uint32_t Line = (Offset + i) / kSaveLineSize;
            const uint32_t Check = SaveLineCheck(i);
            if (LineChecks[Line] != Check) ++*pChanged;
            if (NoteLine(Line, Check, Relaxed)) ++New;
        }
    }
    return New == 0 ? ESP_OK : ESP_ERR_NOT_FINISHED;
}

// Looks at the save memory without copying it. *pSaving: the game has saved
// something since the last look.
static esp_err_t WatchSave(bool *pSaving)
{
    *pSaving = false;
    // From the start in any case: asking for block 0 is what makes the FPGA
    // write its cache back.
    const uint32_t End = ActiveSaveArea != NULL
        ? (ActiveSaveArea->LastLine + 1u) * kSaveLineSize : ActiveInfo.RamSize;
    for (uint32_t Offset = 0; Offset < End; Offset += sizeof(TransferBuffer))
    {
        ESP_RETURN_ON_ERROR(
            ReadSaveBlock((uint8_t)(Offset / sizeof(TransferBuffer))), TAG,
            "watch save");
        const size_t Count = SaveBlockBytes(Offset);
        for (size_t i = 0; i < Count; i += kSaveLineSize)
        {
            const uint32_t Line = (Offset + i) / kSaveLineSize;
            const uint32_t Check = SaveLineCheck(i);
            if (LinesKnown) *pSaving |= NoteLine(Line, Check, false);
            else LineChecks[Line] = Check;
        }
    }
    LinesKnown = true;
    return ESP_OK;
}

// Copies the game's save memory to the save file. The old file stays until the
// new one is complete and checked: unless Busy the game must not have
// written at all meanwhile, otherwise see CheckBusyCopy.
static esp_err_t WriteSaveFile(bool Busy, bool Relaxed, unsigned *pChanged)
{
    char Temp[kPathSize];
    ESP_RETURN_ON_ERROR(MakeSidecarPath(ActiveSavePath, ".tmp", Temp), TAG,
                        "save temporary path");
    ESP_RETURN_ON_ERROR(RecoverSavePublish(ActiveSavePath), TAG,
                        "recover save publication");
    if (unlink(Temp) != 0 && errno != ENOENT)
    {
        return ESP_FAIL;
    }

    FILE *pSave = fopen(Temp, "wb");
    if (pSave == NULL)
    {
        return ESP_FAIL;
    }
    if (setvbuf(pSave, NULL, _IONBF, 0) != 0)
    {
        (void)fclose(pSave);
        (void)unlink(Temp);
        return ESP_FAIL;
    }

    esp_err_t Result = ESP_OK;
    for (uint32_t Offset = 0; Result == ESP_OK && Offset < ActiveInfo.RamSize;
         Offset += sizeof(TransferBuffer))
    {
        Result = ReadSaveBlock((uint8_t)(Offset / sizeof(TransferBuffer)));
        const size_t Count = SaveBlockBytes(Offset);
        for (size_t i = 0; Result == ESP_OK && Busy && i < Count;
             i += kSaveLineSize)
        {
            // Whatever changed since the last look is in this copy.
            (void)NoteLine((Offset + i) / kSaveLineSize, SaveLineCheck(i), Relaxed);
        }
        if (Result == ESP_OK &&
            fwrite(TransferBuffer, 1, Count, pSave) != Count)
        {
            Result = ESP_FAIL;
        }
    }
    if (Result == ESP_OK)
    {
        Result = Busy ? CheckBusyCopy(Relaxed, pChanged) : CheckSaveUntouched();
    }

    if (Result == ESP_OK)
    {
        Result = FinishSaveFile(&pSave);
    }
    else
    {
        (void)fclose(pSave);
        pSave = NULL;
    }
    if (Result == ESP_OK)
    {
        Result = PublishSaveTemp(ActiveSavePath, Temp,
                                 ActiveInfo.RamSize);
    }
    if (Result != ESP_OK)
    {
        (void)unlink(Temp);
    }
    return Result;
}

static esp_err_t PersistActiveSave(void)
{
    if (!Active || ActiveInfo.RamSize == 0 ||
        !ActiveInfo.Mapper.HasBattery || ActiveSavePath[0] == '\0')
    {
        ActiveSavePending = false;
        return ESP_OK;
    }

    bool Dirty = false;
    ESP_RETURN_ON_ERROR(QueryVirtualSaveDirty(&Dirty), TAG,
                        "check virtual save");
    ActiveSavePending |= Dirty;
    if (!ActiveSavePending)
    {
        return ESP_OK;
    }

    const esp_err_t Result = WriteSaveFile(false, false, NULL);
    ActiveSavePending = Result != ESP_OK;
    if (Result == ESP_OK)
    {
        GameSavePending = false;
        printf("VIRTUAL_CART_SAVE=PASS path=%s bytes=%lu\n", ActiveSavePath,
               (unsigned long)ActiveInfo.RamSize);
    }
    return Result;
}

static esp_err_t QuiesceActiveGame(void)
{
    CartLinkResponse_t Response = {0};
    ESP_RETURN_ON_ERROR(VirtualCommand(kVirtualCommandQuiesce, NULL,
                                       &Response), TAG, "virtual quiesce");
    for (unsigned Poll = 0; Poll < kVirtualPreparePolls; ++Poll)
    {
        ESP_RETURN_ON_ERROR(VirtualCommand(kVirtualCommandStatus, NULL,
                                           &Response), TAG, "virtual quiesce status");
        const uint16_t Status = (uint16_t)Response.Data[0] |
                                ((uint16_t)Response.Data[1] << 8);
        if ((Status & (kVirtualStatusEnabled | kVirtualStatusQuiesced)) ==
                      (kVirtualStatusEnabled | kVirtualStatusQuiesced))
            return ESP_OK;
        vTaskDelay(1);
    }
    return ESP_ERR_TIMEOUT;
}

static void ResumeActiveGame(void)
{
    CartLinkResponse_t Response = {0};
    (void)VirtualCommand(kVirtualCommandResume, NULL, &Response);
}

static esp_err_t PersistActiveDataForTransition(void)
{
    if (!Active) return ESP_OK;
    esp_err_t Result = QuiesceActiveGame();
    if (Result != ESP_OK)
    {
        ResumeActiveGame();
        return Result;
    }
    for (unsigned Pass = 0; Pass < kForcedSavePasses; ++Pass)
    {
        Result = PersistActiveSave();
        if (Result != ESP_ERR_NOT_FINISHED)
        {
            break;
        }
        vTaskDelay(1);
    }
    if (Result == ESP_OK) Result = PersistActiveRtc();
    if (Result != ESP_OK) ResumeActiveGame();
    return Result;
}

static bool IsBusyGame(void)
{
    return BusyPasses >= kBusySavePasses;
}

static bool TimeReached(TickType_t At)
{
    return (int32_t)(xTaskGetTickCount() - At) >= 0;
}

static void StartBusyGame(void)
{
    BusyPasses = kBusySavePasses;
    LinesKnown = false;
    SaveBudget = kSaveBudget;
    SaveBudgetAt = NextWatchAt = xTaskGetTickCount();
    NextSaveAt = SaveBudgetAt + pdMS_TO_TICKS(kBusySaveInterval_ms);
}

// A busy game: is there anything to do now?
static bool WatchDue(void)
{
    return (ActiveSavePending || !LinesKnown) && TimeReached(NextWatchAt);
}

// Has a look. *pCopy: time to copy the save memory to the file, because the
// game has saved (and is done with it), or because the regular copy is due.
static esp_err_t WatchBusyGame(bool *pCopy)
{
    *pCopy = false;
    NextWatchAt = xTaskGetTickCount() + pdMS_TO_TICKS(kBusySaveRetry_ms);
    if (LineChecks == NULL)
    {
        const size_t Lines = ActiveInfo.RamSize / kSaveLineSize;
        LineChecks = heap_caps_malloc(Lines * (sizeof(*LineChecks) + 1u), MALLOC_CAP_8BIT);
        if (LineChecks == NULL) return ESP_ERR_NO_MEM;
        LineHistory = (uint8_t *)(LineChecks + Lines);
        LinesKnown = false;
    }
    if (!LinesKnown)
    {
        memset(LineHistory, 0, ActiveInfo.RamSize / kSaveLineSize);
    }

    bool Saving = false;
    ESP_RETURN_ON_ERROR(WatchSave(&Saving), TAG, "watch save");

    const TickType_t Now = xTaskGetTickCount();
    while (SaveBudget < kSaveBudget &&
           TimeReached(SaveBudgetAt + pdMS_TO_TICKS(kSaveBudgetRefill_ms)))
    {
        ++SaveBudget;
        SaveBudgetAt += pdMS_TO_TICKS(kSaveBudgetRefill_ms);
    }
    if (SaveBudget == kSaveBudget) SaveBudgetAt = Now;

    if (Saving && !GameSavePending)
    {
        GameSavePending = true;
        GameSaveSince = Now;
    }
    NextWatchAt = Now + pdMS_TO_TICKS(Saving ? kWatchSettle_ms : kWatchPeriod_ms);
    if (Saving && Now - GameSaveSince < pdMS_TO_TICKS(kWatchForce_ms)) return ESP_OK;
    *pCopy = TimeReached(NextSaveAt) || (GameSavePending && SaveBudget > 0);
    return ESP_OK;
}

// Copies the save memory of a game that never leaves it alone. The game is not
// paused: that would cost it time. The memory is read twice instead, and the
// parts where the actual saves are must be the same both times.
static esp_err_t PersistBusySave(void)
{
    const uint32_t Lines = ActiveInfo.RamSize / kSaveLineSize;
    const bool Relaxed = GameSavePending &&
        xTaskGetTickCount() - GameSaveSince >= pdMS_TO_TICKS(kWatchForce_ms);
    unsigned Changed = 0;
    const esp_err_t Result = WriteSaveFile(true, Relaxed, &Changed);
    const TickType_t Now = xTaskGetTickCount();
    if (Result != ESP_OK)
    {
        if (Result == ESP_ERR_NOT_FINISHED && !GameSavePending)
        {
            GameSavePending = true;
            GameSaveSince = Now;
        }
        NextWatchAt = Now + pdMS_TO_TICKS(kBusySaveRetry_ms);
        if (!GameSavePending) NextSaveAt = Now + pdMS_TO_TICKS(kBusySaveInterval_ms);
        return Result;
    }

    // What changed since the copy is not in the file yet.
    ActiveSavePending = Changed != 0;
    NextSaveAt = Now + pdMS_TO_TICKS(kBusySaveInterval_ms);
    if (GameSavePending)
    {
        GameSavePending = false;
        if (SaveBudget > 0) --SaveBudget;
        printf("VIRTUAL_CART_SAVE=PASS path=%s bytes=%lu (the game saved, in the file after %lu ms, %u of %lu parts in use)\n",
               ActiveSavePath, (unsigned long)ActiveInfo.RamSize,
               (unsigned long)pdTICKS_TO_MS(Now - GameSaveSince), Changed, (unsigned long)Lines);
    }
    else
    {
        printf("VIRTUAL_CART_SAVE=PASS path=%s bytes=%lu (busy game, %u of %lu parts in use)\n",
               ActiveSavePath, (unsigned long)ActiveInfo.RamSize, Changed, (unsigned long)Lines);
    }
    if (Changed == 0 && ActiveSaveArea == NULL) BusyPasses = 0;     // it stopped: back to normal
    return ESP_OK;
}

static esp_err_t PersistFromRunningGame(void)
{
    if (IsBusyGame()) return PersistBusySave();

    const esp_err_t Result = PersistActiveSave();
    if (Result == ESP_OK)
    {
        BusyPasses = 0;
    }
    else if (Result == ESP_ERR_NOT_FINISHED && ++BusyPasses == kBusySavePasses)
    {
        StartBusyGame();
        GameSavePending = true;             // it may well have saved by now
        GameSaveSince = xTaskGetTickCount();
        printf("VIRTUAL_CART_SAVE=BUSY the game keeps writing to its save memory\n");
    }
    return Result;
}

// SAVING... from when the game saves until that is in the file, then SAVED.
static void UpdateSaveMessage(void)
{
    const bool Playing = VirtualCart_IsActive();
    const bool Unsaved = Playing &&
        (IsBusyGame() ? GameSavePending : ActiveSavePending);
    SaveMessage_t Next = SaveMessage;
    if (Unsaved) Next = kSaveMessage_Saving;
    else if (!Playing) Next = kSaveMessage_None;
    else if (SaveMessage != kSaveMessage_None &&
             TimeReached(SaveMessageSince + pdMS_TO_TICKS(kSaveMessage_ms)))
    {
        Next = SaveMessage == kSaveMessage_Saving ? kSaveMessage_Saved
                                                  : kSaveMessage_None;
    }
    if (Next != SaveMessage) SaveMessageSince = xTaskGetTickCount();
    SaveMessage = Next;
    AudioBackend_SetSaveMessage(Next);
}

// FPGA 18.43+ reads each block of an SD game twice and reads it again if the
// two differ (a 4-bit count). Say so in the log: it is the slip that froze Super Mario Land 2.
static void ReportRereads(void)
{
    const TickType_t Now = xTaskGetTickCount();
    if (Now - RereadCheckedAt < pdMS_TO_TICKS(kRereadCheckPeriod_ms)) return;
    RereadCheckedAt = Now;

    CartLinkResponse_t First = {0}, Second = {0};
    if (VirtualCommand(kVirtualCommandStatus, NULL, &First) != ESP_OK) return;
    if (RereadKnown && First.Data[3] == RereadCount) return;
    if (VirtualCommand(kVirtualCommandStatus, NULL, &Second) != ESP_OK ||
        First.Data[3] != Second.Data[3])
    {
        return;     // caught it changing: next time
    }
    if (RereadKnown)
    {
        printf("SD_GAME_MEMORY caught %u bad block read(s), read again\n",
               (unsigned)((First.Data[3] - RereadCount) & 0x0F));
    }
    RereadCount = First.Data[3];
    RereadKnown = true;
}

static void ClearActiveSave(void)
{
    memset(&ActiveInfo, 0, sizeof(ActiveInfo));
    ActiveSavePath[0] = '\0';
    ActiveRtcPath[0] = '\0';
    ActiveSavePending = false;
    BusyPasses = 0;
    GameSavePending = false;
    ActiveSaveArea = NULL;
    LinesKnown = false;
    heap_caps_free(LineChecks);
    LineChecks = NULL;
    LineHistory = NULL;
    ActiveRtcPersistedState = 0;
    ActiveRtcPersistedValid = false;
    ActiveRtcSupported = false;
    ActiveRtcLastCheck = 0;
}

static esp_err_t PrepareAndWaitForReset(const VirtualCartInfo_t *pInfo,
                                        bool *pRtcSupported)
{
    CartLinkResponse_t Response = {0};
    ESP_RETURN_ON_ERROR(
        VirtualCommand(kVirtualCommandPrepare |
                       (pInfo->Mbc1m ? kVirtualStartMbc1m : 0),
                       pInfo, &Response),
        TAG, "virtual prepare");

    const uint16_t Required = kVirtualStatusDisableSeen |
                              kVirtualStatusResetAsserted;
    for (unsigned Poll = 0; Poll < kVirtualPreparePolls; ++Poll)
    {
        ESP_RETURN_ON_ERROR(VirtualCommand(kVirtualCommandStatus, NULL,
                                           &Response),
                            TAG, "virtual prepare status");
        const uint16_t Status = (uint16_t)Response.Data[0] |
                                ((uint16_t)Response.Data[1] << 8);
        if ((Status & Required) == Required &&
            (Status & kVirtualStatusEnabled) == 0)
        {
            if (pRtcSupported != NULL)
            {
                *pRtcSupported =
                    (Response.Data[1] & kVirtualCapabilityRtcState) != 0;
            }
            return ESP_OK;
        }
        vTaskDelay(1);
    }
    return ESP_ERR_TIMEOUT;
}

static esp_err_t StartAndWaitForFrame(const VirtualCartInfo_t *pInfo,
                                      uint32_t RtcState,
                                      bool *pRtcSupported)
{
    const uint16_t Required = kVirtualStatusEnabled |
                              kVirtualStatusInitialized |
                              kVirtualStatusDisableSeen |
                              kVirtualStatusResetAsserted |
                              kVirtualStatusResetReleased |
                              kVirtualStatusBootRomHigh |
                              kVirtualStatusBootRomExited |
                              kVirtualStatusPostExitFrame;
    for (unsigned Attempt = 0; Attempt < kVirtualBootAttempts; ++Attempt)
    {
        CartLinkResponse_t Response = {0};
        uint16_t PreviousStatus = UINT16_MAX;
        ESP_RETURN_ON_ERROR(RestoreRtcState(pInfo, RtcState,
                                            *pRtcSupported), TAG,
                            "restore RTC before start");
        ESP_RETURN_ON_ERROR(
            VirtualCommand(kVirtualCommandStart |
                           (pInfo->Mbc1m ? kVirtualStartMbc1m : 0),
                           pInfo, &Response),
            TAG, "virtual start");
        for (unsigned Poll = 0; Poll < kVirtualBootPolls; ++Poll)
        {
            ESP_RETURN_ON_ERROR(VirtualCommand(kVirtualCommandStatus, NULL,
                                               &Response),
                                TAG, "virtual status");
            const uint16_t Status = (uint16_t)Response.Data[0] |
                                    ((uint16_t)Response.Data[1] << 8);
            if (Status != PreviousStatus)
            {
                printf("VIRTUAL_CART_LIFECYCLE attempt=%u flags=0x%03x "
                       "enabled=%u initialized=%u disable=%u "
                       "reset_assert=%u reset_release=%u boot_high=%u "
                       "boot_exit=%u post_frame=%u\n",
                       Attempt + 1, Status,
                       !!(Status & kVirtualStatusEnabled),
                       !!(Status & kVirtualStatusInitialized),
                       !!(Status & kVirtualStatusDisableSeen),
                       !!(Status & kVirtualStatusResetAsserted),
                       !!(Status & kVirtualStatusResetReleased),
                       !!(Status & kVirtualStatusBootRomHigh),
                       !!(Status & kVirtualStatusBootRomExited),
                       !!(Status & kVirtualStatusPostExitFrame));
                PreviousStatus = Status;
            }
            if (Response.Count == 4 && (Status & Required) == Required)
            {
                return ESP_OK;
            }
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        printf("VIRTUAL_CART_ATTEMPT_TIMEOUT attempt=%u flags=0x%03x\n",
               Attempt + 1, PreviousStatus);
        if (Attempt + 1 < kVirtualBootAttempts)
        {
            printf("VIRTUAL_CART_RETRY attempt=%u\n", Attempt + 2);
            ESP_RETURN_ON_ERROR(PrepareAndWaitForReset(pInfo,
                                                       pRtcSupported), TAG,
                                "virtual retry prepare");
        }
    }
    return ESP_ERR_TIMEOUT;
}

// The running game has a battery save / a clock kept on the SD card.
static bool HasBatterySave(void)
{
    return Active && ActiveInfo.RamSize != 0 &&
        ActiveInfo.Mapper.HasBattery && ActiveSavePath[0] != '\0';
}

static bool HasSavedRtc(void)
{
    return Active && ActiveInfo.Mapper.HasRtc && ActiveRtcSupported &&
        ActiveRtcPath[0] != '\0';
}

// With BuiltInStart set, pPath is only its name for the log.
static esp_err_t RunLoad(const char *pPath)
{
    const bool BuiltIn = BuiltInStart != NULL;
    esp_err_t Result = ESP_FAIL;
    sdmmc_card_t *pCard = NULL;
    FILE *pRom = NULL;
    bool Mounted = false;
    bool BulkOpen = false;
    bool CloseMenu = false;
    bool VirtualDisturbed = false;
    VirtualCartInfo_t Info = {0};
    char SelectedSavePath[kPathSize] = {0};
    char SelectedRtcPath[kPathSize] = {0};
    uint32_t RtcState = 0;
    bool RtcPresent = false;
    bool RtcSupported = false;

    if (!BuiltIn || HasBatterySave() || HasSavedRtc())
    {
        Result = SDCard_Mount(&pCard);
        if (Result != ESP_OK) goto Cleanup;
        Mounted = true;
    }

    if (!BuiltIn)
    {
        pRom = fopen(pPath, "rb");
        if (pRom == NULL)
        {
            Result = ESP_ERR_NOT_FOUND;
            goto Cleanup;
        }
    }
    Result = DecodeHeader(pRom, &Info);
    if (Result != ESP_OK) goto Cleanup;
    SoundFx_ResetGame();        // game sound check: a new game, a new level
    AudioBackend_SetGbModeBoot(false);  // SD games: GAME BOY MODE is in the ROM copy (below)
    {
        const char *const pListName = RomFolders_ListName(pPath);
        Info.GbMode = pListName != NULL && GbMode_IsOn(GB_MODE_LIST, pListName);
    }

    printf("VIRTUAL_CART_START path=%s title=\"%s\" mapper=\"%s\" rom=%lu save=%lu mbc1m=%u gbmode=%u\n",
           pPath, Info.Title, CartMapper_TypeName(Info.Mapper.Type),
           (unsigned long)Info.RomSize, (unsigned long)Info.RamSize,
           Info.Mbc1m ? 1u : 0u, Info.GbMode ? 1u : 0u);

    Result = CartBulk_Begin();
    if (Result != ESP_OK) goto Cleanup;
    BulkOpen = true;

    if (Active)
    {
        Result = PersistActiveDataForTransition();
        if (Result != ESP_OK) goto Cleanup;
    }

    VirtualDisturbed = true;
    Result = PrepareAndWaitForReset(&Info, &RtcSupported);
    if (Result != ESP_OK) goto Cleanup;
    SetActive(false);
    ClearActiveSave();

    Result = UploadRom(pRom, &Info);
    if (Result != ESP_OK) goto Cleanup;
    if (pRom != NULL && fclose(pRom) != 0)
    {
        pRom = NULL;
        Result = ESP_FAIL;
        goto Cleanup;
    }
    pRom = NULL;

    Result = UploadSave(pPath, &Info, SelectedSavePath);
    if (Result != ESP_OK) goto Cleanup;

    Result = LoadRtcState(pPath, &Info, SelectedRtcPath, &RtcState,
                          &RtcPresent);
    if (Result != ESP_OK) goto Cleanup;

    if (Info.Mapper.HasRtc && !RtcSupported)
    {
        printf("VIRTUAL_CART_RTC=UNSUPPORTED reason=fpga-capability\n");
    }
    Result = StartAndWaitForFrame(&Info, RtcState, &RtcSupported);
    if (Result != ESP_OK) goto Cleanup;

    ActiveInfo = Info;
    (void)snprintf(ActiveSavePath, sizeof(ActiveSavePath), "%s",
                   SelectedSavePath);
    (void)snprintf(ActiveRtcPath, sizeof(ActiveRtcPath), "%s",
                   SelectedRtcPath);
    ActiveSavePending = false;
    ActiveRtcPersistedState = RtcState;
    ActiveRtcPersistedValid = RtcPresent;
    ActiveRtcSupported = RtcSupported;
    ActiveRtcLastCheck = xTaskGetTickCount();
    for (size_t i = 0; i < sizeof(kSaveAreas) / sizeof(kSaveAreas[0]); ++i)
    {
        if (Info.Mapper.HasBattery && Info.RamSize == kSaveAreas[i].RamSize &&
            strcmp(Info.Title, kSaveAreas[i].pTitle) == 0)
        {
            ActiveSaveArea = &kSaveAreas[i];
            StartBusyGame();
        }
    }
    SetActive(true);
    printf("VIRTUAL_CART=PASS title=\"%s\"\n", Info.Title);
    CloseMenu = RomBrowserUI_SetComplete();

Cleanup:
    if (pRom != NULL) (void)fclose(pRom);
    if (BulkOpen) CartBulk_End();
    if (Mounted)
    {
        const esp_err_t UnmountResult = SDCard_Unmount(pCard);
        if (Result == ESP_OK && UnmountResult != ESP_OK)
        {
            Result = UnmountResult;
        }
    }
    if (Result == ESP_OK && CloseMenu)
    {
        const esp_err_t CloseResult = RomBrowser_CloseMenu();
        printf("ROM_BROWSER_CLOSE=%s error=%s\n",
               CloseResult == ESP_OK ? "PASS" : "FAIL",
               esp_err_to_name(CloseResult));
    }
    if (Result != ESP_OK)
    {
        if (VirtualDisturbed)
        {
            CartLinkResponse_t Response = {0};
            (void)VirtualCommand(kVirtualCommandStop, NULL, &Response);
            SetActive(false);
            ClearActiveSave();
        }
        printf("VIRTUAL_CART=FAIL error=%s\n", esp_err_to_name(Result));
        RomBrowserUI_SetError(Result);
    }
    return Result;
}

static void LoadTask(void *pArg)
{
    (void)pArg;
    PwrMgr_InhibitSleep();
    while (!BeginRequestedLoad()) vTaskDelay(1);
    (void)RunLoad(PendingPath);
    PwrMgr_AllowSleep();
    (void)SetRunning(false);
    (void)SetLoadRequested(false);
    vTaskDelete(NULL);
}

// pPath: a resolved path, or with pStart the built-in ROM's name.
static esp_err_t RequestLoad(const char *pPath, const uint8_t *pStart, size_t Size)
{
    if (PCBackup_IsEnabled() || CartBackup_IsPCModeActive())
    {
        return ESP_ERR_INVALID_STATE;
    }
    if (!SetLoadRequested(true))
    {
        return ESP_ERR_INVALID_STATE;
    }
    if (PCBackup_IsEnabled() || CartBackup_IsPCModeActive())
    {
        (void)SetLoadRequested(false);
        return ESP_ERR_INVALID_STATE;
    }
    (void)snprintf(PendingPath, sizeof(PendingPath), "%s", pPath);
    BuiltInStart = pStart;
    BuiltInSize = Size;
    if (xTaskCreate(LoadTask, "virtual_cart", kLoadTaskStack, NULL,
                    kLoadTaskPriority, NULL) != pdPASS)
    {
        (void)SetLoadRequested(false);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t VirtualCart_Start(const char *pPath)
{
    char Resolved[kPathSize];
    ESP_RETURN_ON_ERROR(ResolvePath(pPath, Resolved), TAG, "ROM path");
    return RequestLoad(Resolved, NULL, 0);
}

esp_err_t VirtualCart_StartBuiltIn(const uint8_t *pStart, size_t Size)
{
    if (pStart == NULL || Size < kHeaderSize) return ESP_ERR_INVALID_ARG;
    return RequestLoad("(built in)", pStart, Size);
}

esp_err_t VirtualCart_Stop(void)
{
    if (!SetRunning(true)) return ESP_ERR_INVALID_STATE;

    esp_err_t Result = ESP_OK;
    sdmmc_card_t *pCard = NULL;
    bool Mounted = false;
    bool BulkOpen = false;
    bool Quiesced = false;
    CartLinkResponse_t Response = {0};
    if (HasBatterySave() || HasSavedRtc())
    {
        Result = SDCard_Mount(&pCard);
        if (Result != ESP_OK) goto Cleanup;
        Mounted = true;
        Result = CartBulk_Begin();
        if (Result != ESP_OK) goto Cleanup;
        BulkOpen = true;
    }
    Result = PersistActiveDataForTransition();
    if (Result != ESP_OK) goto Cleanup;
    Quiesced = Active;

    Result = VirtualCommand(kVirtualCommandStop, NULL, &Response);
    if (Result == ESP_OK)
    {
        SetActive(false);
        ClearActiveSave();
    }

Cleanup:
    if (Result != ESP_OK && Quiesced && Active) ResumeActiveGame();
    if (BulkOpen) CartBulk_End();
    if (Mounted)
    {
        const esp_err_t UnmountResult = SDCard_Unmount(pCard);
        if (Result == ESP_OK && UnmountResult != ESP_OK)
        {
            Result = UnmountResult;
        }
    }
    (void)SetRunning(false);
    return Result;
}

static void SaveTask(void *pArg)
{
    (void)pArg;
    for (;;)
    {
        vTaskDelay(pdMS_TO_TICKS(kSavePollPeriod_ms));
        if (!VirtualCart_IsActive() || !SetRunning(true))
        {
            if (SaveMessage != kSaveMessage_None && !VirtualCart_IsBusy()) UpdateSaveMessage();
            continue;
        }

        esp_err_t Result = ESP_OK;
        sdmmc_card_t *pCard = NULL;
        bool Mounted = false;
        bool BulkOpen = false;
        ReportRereads();
        const bool HasBatteryRam = ActiveInfo.RamSize != 0 &&
            ActiveInfo.Mapper.HasBattery && ActiveSavePath[0] != '\0';
        const bool HasRtc = ActiveInfo.Mapper.HasRtc && ActiveRtcSupported &&
            ActiveRtcPath[0] != '\0';
        const TickType_t Now = xTaskGetTickCount();
        const bool RtcDue = HasRtc &&
            (Now - ActiveRtcLastCheck >=
             pdMS_TO_TICKS(kRtcPersistPeriod_ms));
        if (RtcDue)
        {
            ActiveRtcLastCheck = Now;
        }
        if (HasBatteryRam)
        {
            bool Dirty = false;
            Result = QueryVirtualSaveDirty(&Dirty);
            if (Result == ESP_OK)
            {
                ActiveSavePending |= Dirty;
            }
        }
        bool DoSave = Result == ESP_OK && HasBatteryRam && ActiveSavePending;
        if (Result == ESP_OK && HasBatteryRam && IsBusyGame())
        {
            DoSave = false;
            if (WatchDue())
            {
                Result = CartBulk_Begin();
                BulkOpen = Result == ESP_OK;
                if (BulkOpen) Result = WatchBusyGame(&DoSave);
            }
        }
        UpdateSaveMessage();
        if (Result == ESP_OK && (DoSave || RtcDue))
        {
            Result = SDCard_Mount(&pCard);
            Mounted = Result == ESP_OK;
        }
        if (Result == ESP_OK && Mounted && DoSave && !BulkOpen)
        {
            Result = CartBulk_Begin();
            BulkOpen = Result == ESP_OK;
        }
        if (Result == ESP_OK && DoSave)
        {
            Result = PersistFromRunningGame();
        }
        if (Result == ESP_OK && Mounted && HasRtc)
        {
            Result = PersistActiveRtc();
        }

        if (BulkOpen) CartBulk_End();
        if (Mounted)
        {
            const esp_err_t UnmountResult = SDCard_Unmount(pCard);
            if (Result == ESP_OK && UnmountResult != ESP_OK)
            {
                Result = UnmountResult;
            }
        }
        if (Result != ESP_OK && Result != ESP_ERR_NOT_FINISHED)
        {
            printf("VIRTUAL_CART_SAVE=DEFERRED error=%s\n",
                   esp_err_to_name(Result));
        }
        UpdateSaveMessage();
        (void)SetRunning(false);
    }
}

static int LoadCommand(int argc, char **argv)
{
    if (argc != 2)
    {
        printf("usage: cartload <file.gb|file.gbc>\n");
        return 1;
    }
    const esp_err_t Result = VirtualCart_Start(argv[1]);
    printf("VIRTUAL_CART_LAUNCH=%s error=%s\n",
           Result == ESP_OK ? "PASS" : "FAIL", esp_err_to_name(Result));
    return Result == ESP_OK ? 0 : 1;
}

static int StopCommand(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    const esp_err_t Result = VirtualCart_Stop();
    printf("VIRTUAL_CART_STOP=%s error=%s\n",
           Result == ESP_OK ? "PASS" : "FAIL", esp_err_to_name(Result));
    return Result == ESP_OK ? 0 : 1;
}

esp_err_t VirtualCart_RegisterConsoleCommands(void)
{
    const esp_console_cmd_t Load = {
        .command = "cartload",
        .help = "Load a supported GB/GBC backup from /sdcard/CHROMAGIC/BACKUPS",
        .hint = "<file.gb|file.gbc>",
        .func = LoadCommand,
        .argtable = NULL,
    };
    const esp_console_cmd_t Stop = {
        .command = "cartstop",
        .help = "Stop the active SD-backed virtual cartridge",
        .hint = NULL,
        .func = StopCommand,
        .argtable = NULL,
    };
    esp_err_t Result = esp_console_cmd_register(&Load);
    if (Result == ESP_OK) Result = esp_console_cmd_register(&Stop);
    if (Result != ESP_OK) return Result;
    return xTaskCreate(SaveTask, "virtual_save", kSaveTaskStack, NULL,
                       kSaveTaskPriority, NULL) == pdPASS
        ? ESP_OK : ESP_ERR_NO_MEM;
}
