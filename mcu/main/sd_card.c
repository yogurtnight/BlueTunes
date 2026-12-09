#include "sd_card.h"

#include "driver/sdmmc_host.h"
#include "esp_console.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum {
    // Raised from 2: the music player keeps one file open for the length of a
    // song while a backup may copy (two files) at the same time. Each slot
    // costs a FATFS file object with its own sector buffer, which is why the
    // sector size is set to 512 in sdkconfig.defaults.
    kMaxOpenFiles = 3,
    kAllocationUnitSize = 16 * 1024,
    kMountLockWait_ms = 1000,
};

// The card is mounted on first use and stays mounted until the last user
// unmounts it (reference counted). Before this change only one feature could
// have the card mounted at a time, which would have let the music player block
// game saves for the length of a song. FATFS is built reentrant, so parallel
// file operations from different tasks are safe.
//
// MountLock only guards the bookkeeping and the mount/unmount calls themselves.
// It is never held between SDCard_Mount and SDCard_Unmount, so the task that
// unmounts does not have to be the one that mounted.
static StaticSemaphore_t MountLockStorage;
static SemaphoreHandle_t MountLock;
static portMUX_TYPE LockInitLock = portMUX_INITIALIZER_UNLOCKED;
static sdmmc_card_t *SharedCard;
static uint32_t MountRefCount;

static const char *const TAG = "SDCard";
static const char *const MountPoint = SDCARD_MOUNT_POINT;
static const char *const ProbePath = "/sdcard/CHRMTEST.TMP";
static const uint8_t ProbeData[] = {'C', 'H', 'R', 'M'};

static bool CardResponded;
static int LastCommand;
static esp_err_t LastCommandError;

static esp_err_t MountTransaction(int Slot, sdmmc_command_t *Command)
{
    const esp_err_t Result = sdmmc_host_do_transaction(Slot, Command);
    LastCommand = Command->opcode;
    LastCommandError = Result == ESP_OK ? Command->error : Result;
    if (LastCommandError == ESP_OK && (Command->flags & SCF_RSP_PRESENT))
        CardResponded = true;
    return Result;
}

esp_err_t SDCard_Mount(sdmmc_card_t **const ppCard)
{
    if (ppCard == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }

    portENTER_CRITICAL(&LockInitLock);
    if (MountLock == NULL) MountLock = xSemaphoreCreateMutexStatic(&MountLockStorage);
    portEXIT_CRITICAL(&LockInitLock);
    if (MountLock == NULL) return ESP_ERR_NO_MEM;
    if (xSemaphoreTake(MountLock, pdMS_TO_TICKS(kMountLockWait_ms)) != pdTRUE) return ESP_ERR_INVALID_STATE;
    *ppCard = NULL;

    if (MountRefCount > 0 && SharedCard != NULL)
    {
        // Already mounted by another user: share it.
        ++MountRefCount;
        *ppCard = SharedCard;
        xSemaphoreGive(MountLock);
        return ESP_OK;
    }

    sdmmc_host_t Host = SDMMC_HOST_DEFAULT();
    Host.do_transaction = MountTransaction;
    CardResponded = false;
    LastCommand = -1;
    LastCommandError = ESP_OK;
    sdmmc_slot_config_t Slot = SDMMC_SLOT_CONFIG_DEFAULT();
    Slot.width = 1;
    Slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

    const esp_vfs_fat_sdmmc_mount_config_t MountConfig = {
        .format_if_mount_failed = false,
        .max_files = kMaxOpenFiles,
        .allocation_unit_size = kAllocationUnitSize,
    };

    const size_t FreeBefore = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    esp_err_t Result = esp_vfs_fat_sdmmc_mount(MountPoint, &Host, &Slot, &MountConfig, ppCard);
    printf("SDCARD mount took %d bytes (free %u)\n",
           (int)FreeBefore - (int)heap_caps_get_free_size(MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT));
    if (Result != ESP_OK)
    {
        printf("SDCARD_MOUNT error=%s responded=%u command=%d command_error=%s\n",
               esp_err_to_name(Result), CardResponded ? 1 : 0, LastCommand,
               esp_err_to_name(LastCommandError));
        if (Result == ESP_ERR_TIMEOUT && !CardResponded)
            Result = ESP_ERR_NOT_FOUND;
        *ppCard = NULL;
    }
    else
    {
        SharedCard = *ppCard;
        MountRefCount = 1;
    }
    xSemaphoreGive(MountLock);
    return Result;
}

esp_err_t SDCard_ProbeReadWrite(void)
{
    esp_err_t Result = ESP_FAIL;
    bool CreatedProbe = false;
    FILE *pFile = NULL;

    struct stat ExistingFile;
    if (stat(ProbePath, &ExistingFile) == 0)
    {
        ESP_LOGE(TAG, "Refusing to replace existing probe path %s", ProbePath);
        printf("SDTEST_STAGE=probe_exists\r\n");
        return ESP_ERR_INVALID_STATE;
    }
    if (errno != ENOENT)
    {
        ESP_LOGE(TAG, "Cannot inspect probe path: errno=%d", errno);
        printf("SDTEST_STAGE=stat errno=%d\r\n", errno);
        return ESP_FAIL;
    }

    pFile = fopen(ProbePath, "wb");
    if (pFile == NULL)
    {
        ESP_LOGE(TAG, "Probe create failed: errno=%d", errno);
        printf("SDTEST_STAGE=create errno=%d\r\n", errno);
        return ESP_FAIL;
    }
    CreatedProbe = true;

    if (fwrite(ProbeData, sizeof(ProbeData), 1, pFile) != 1)
    {
        ESP_LOGE(TAG, "Probe write failed: errno=%d", errno);
        printf("SDTEST_STAGE=write errno=%d\r\n", errno);
        goto Cleanup;
    }

    if (fflush(pFile) != 0)
    {
        ESP_LOGE(TAG, "Probe flush failed: errno=%d", errno);
        printf("SDTEST_STAGE=flush errno=%d\r\n", errno);
        goto Cleanup;
    }

    if (fsync(fileno(pFile)) != 0)
    {
        ESP_LOGE(TAG, "Probe sync failed: errno=%d", errno);
        printf("SDTEST_STAGE=sync errno=%d\r\n", errno);
        goto Cleanup;
    }

    if (fclose(pFile) != 0)
    {
        pFile = NULL;
        ESP_LOGE(TAG, "Probe close failed: errno=%d", errno);
        printf("SDTEST_STAGE=write_close errno=%d\r\n", errno);
        goto Cleanup;
    }
    pFile = NULL;

    pFile = fopen(ProbePath, "rb");
    if (pFile == NULL)
    {
        ESP_LOGE(TAG, "Probe reopen failed: errno=%d", errno);
        printf("SDTEST_STAGE=reopen errno=%d\r\n", errno);
        goto Cleanup;
    }

    uint8_t Readback[sizeof(ProbeData)] = {0};
    if ((fread(Readback, sizeof(Readback), 1, pFile) != 1) ||
        (memcmp(Readback, ProbeData, sizeof(ProbeData)) != 0) ||
        (fgetc(pFile) != EOF))
    {
        ESP_LOGE(TAG, "Probe readback did not match");
        printf("SDTEST_STAGE=readback errno=%d\r\n", errno);
        Result = ESP_ERR_INVALID_RESPONSE;
        goto Cleanup;
    }

    Result = ESP_OK;

Cleanup:
    if (pFile != NULL)
    {
        if ((fclose(pFile) != 0) && (Result == ESP_OK))
        {
            ESP_LOGE(TAG, "Probe close failed: errno=%d", errno);
            printf("SDTEST_STAGE=read_close errno=%d\r\n", errno);
            Result = ESP_FAIL;
        }
    }

    if (CreatedProbe && (unlink(ProbePath) != 0))
    {
        ESP_LOGE(TAG, "Probe cleanup failed: errno=%d", errno);
        printf("SDTEST_STAGE=cleanup errno=%d\r\n", errno);
        if (Result == ESP_OK)
        {
            Result = ESP_FAIL;
        }
    }

    return Result;
}

esp_err_t SDCard_RunReadWriteTest(void)
{
    sdmmc_card_t *pCard = NULL;
    esp_err_t Result = SDCard_Mount(&pCard);
    if (Result != ESP_OK)
    {
        ESP_LOGE(TAG, "Mount failed: %s", esp_err_to_name(Result));
        return Result;
    }

    ESP_LOGI(TAG, "Card mounted in conservative 1-bit mode");
    sdmmc_card_print_info(stdout, pCard);

    Result = SDCard_ProbeReadWrite();
    printf("SDTEST_PROBE=%s (%s)\r\n",
           (Result == ESP_OK) ? "PASS" : "FAIL", esp_err_to_name(Result));
    const esp_err_t UnmountResult = SDCard_Unmount(pCard);
    printf("SDTEST_UNMOUNT=%s (%s)\r\n",
           (UnmountResult == ESP_OK) ? "PASS" : "FAIL", esp_err_to_name(UnmountResult));
    if (UnmountResult != ESP_OK)
    {
        ESP_LOGE(TAG, "Unmount failed: %s", esp_err_to_name(UnmountResult));
        if (Result == ESP_OK)
        {
            Result = UnmountResult;
        }
    }

    if (Result == ESP_OK)
    {
        ESP_LOGI(TAG, "SD read/write/sync test passed; card unmounted");
    }

    return Result;
}

esp_err_t SDCard_Unmount(sdmmc_card_t *const pCard)
{
    if (pCard == NULL || MountLock == NULL)
    {
        return ESP_ERR_INVALID_ARG;
    }
    (void)xSemaphoreTake(MountLock, portMAX_DELAY);
    esp_err_t Result = ESP_OK;
    if (MountRefCount == 0 || pCard != SharedCard)
    {
        Result = ESP_ERR_INVALID_STATE;
    }
    else if (--MountRefCount == 0)
    {
        Result = esp_vfs_fat_sdcard_unmount(MountPoint, pCard);
        SharedCard = NULL;
    }
    xSemaphoreGive(MountLock);
    return Result;
}

bool SDCard_IsMounted(void)
{
    return MountRefCount > 0;
}

static int SDTestCommand(const int argc, char **const argv)
{
    (void)argc;
    (void)argv;

    const esp_err_t Result = SDCard_RunReadWriteTest();
    printf("{\"sdtest\":\"%s\",\"error\":\"%s\"}\r\n",
           (Result == ESP_OK) ? "pass" : "fail", esp_err_to_name(Result));
    return (Result == ESP_OK) ? 0 : 1;
}

esp_err_t SDCard_RegisterConsoleCommand(void)
{
    const esp_console_cmd_t Command = {
        .command = "sdtest",
        .help = "Safely test the internal microSD card, then unmount it",
        .hint = NULL,
        .func = SDTestCommand,
        .argtable = NULL,
    };

    return esp_console_cmd_register(&Command);
}
