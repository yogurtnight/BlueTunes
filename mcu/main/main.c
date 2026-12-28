#include <assert.h>
#include <stdio.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "driver/uart.h"
#include "esp_console.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_vfs.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "gfx.h"
#include "board.h"
#include "brightness.h"
#include "language.h"
#include "color_correct_lcd.h"
#include "color_correct_usb.h"
#include "cart_bulk.h"
#include "cart_link.h"
#include "cart_backup.h"
#include "dpad_ctl.h"
#include "fpga_rx.h"
#include "fpga_tx.h"
#include "frameblend.h"
#include "fw.h"
#include "osd.h"
#include "osd_default.h"
#include "low_batt_icon_ctl.h"
#include "style.h"
#include "player_num.h"
#include "pc_backup.h"
#include "pc_backup_mode.h"
#include "screen_transit_ctl.h"
#include "mutex.h"
#include "sd_card.h"
#include "serial_num.h"
#include "settings.h"
#include "silent.h"
#include "pwrmgr.h"
#include "rom_browser.h"
#include "home.h"
#include "virtual_cart.h"
#include "audio_backend.h"

enum {
    kLVGL_TickPeriod_us = 1000u, // 1 millisecond
};

enum {
    // Were 8 KB each. Both tasks only use small local buffers; logging is
    // compiled out. Trimmed to leave RAM for the Bluetooth audio stack.
    kFPGATxTask_StackDepth = 5*1024,   // [bytes]
    kFPGARxTask_StackDepth = 5*1024,   // [bytes]
    kSleepTask_StackDepth  = 4*1024,   // [bytes]
    kTimerTask_StackDepth  = 6*1024,   // [bytes] LVGL; was 8 KB, strip rendering needs less

    kFPGATxTask_Priority = configMAX_PRIORITIES - 10,
    kFPGARxTask_Priority = configMAX_PRIORITIES - 10,
    kSleepTask_Priority  = configMAX_PRIORITIES - 9,
};

static const char *TAG = "main";
static volatile uint8_t fpga_hsync = 0;

static void lvgl_tick(void *arg);

static void persist_storage_init(void);
static void example_lvgl_flush_cb(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *color_map);
static void lvglTimerTask(void* param);
static void send_lines(spi_device_handle_t spi, int ypos, uint16_t *linedata);

static spi_device_handle_t spi;
static lv_disp_draw_buf_t disp_buf; // contains internal graphic buffer(s) called draw buffer(s)
static lv_disp_drv_t disp_drv;      // contains callback functions
static lv_disp_t *disp;

// Having some issue with floating point here so scale 9.6 10x
#define ROWS_PER_XFER_X10 32
#define NUMTRANS 1440/ROWS_PER_XFER_X10
#define PIXELSPERXFER 16*ROWS_PER_XFER_X10
#define BYTESPERXFER PIXELSPERXFER*2

// The OSD is rendered in horizontal strips instead of one full-screen buffer,
// saving ~36 KB of RAM for the Bluetooth stack. Every strip is 16 full-width
// rows = 5 x 1 KB SPI writes at 1 KB-aligned framebuffer addresses, exactly
// the chunks the old full-frame code sent.
#define OSD_STRIP_ROWS        16
#define OSD_STRIP_PIXELS      (160 * OSD_STRIP_ROWS)
#define OSD_STRIP_BYTES       (OSD_STRIP_PIXELS * 2)
#define OSD_TX_PER_STRIP      (OSD_STRIP_BYTES / (BYTESPERXFER))
_Static_assert(OSD_STRIP_BYTES % (BYTESPERXFER) == 0, "strip must be whole 1 KB transfers");
_Static_assert(144 % OSD_STRIP_ROWS == 0, "strips must tile the screen");

static volatile int PendingDisplayTx;

static void notify_lvgl_flush_ready(spi_transaction_t *pTransaction)
{
    if ((pTransaction->cmd & 0x400) == 0 ||
        pTransaction->addr >= 0x00020000u)
    {
        return;
    }

    if (--PendingDisplayTx == 0)
    {
        lv_disp_flush_ready(&disp_drv);
    }
}

// Make LVGL always redraw whole 16-row strips aligned to the strip grid.
static void osd_rounder_cb(lv_disp_drv_t *drv, lv_area_t *area)
{
    (void)drv;
    area->x1 = 0;
    area->x2 = 160 - 1;
    area->y1 = (area->y1 / OSD_STRIP_ROWS) * OSD_STRIP_ROWS;
    area->y2 = ((area->y2 / OSD_STRIP_ROWS) + 1) * OSD_STRIP_ROWS - 1;
}

static void example_lvgl_flush_cb(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *color_map)
{
    if (VirtualCart_IsActive() && !OSD_IsVisible())
    {
        lv_disp_flush_ready(drv);
        return;
    }
    send_lines(spi, area->y1, (uint16_t *)color_map);
}

static void lvgl_tick(void *arg)
{
    /* Tell LVGL how many milliseconds has elapsed. (It was given the period
       in microseconds, so LVGL's clock ran 1000 times too fast: scrolling
       text finished its loop between two frames and never seemed to move,
       and gfx.c repainted the whole menu every frame instead of twice a
       second.) */
    lv_tick_inc(kLVGL_TickPeriod_us / 1000u);
}

static void lvglTimerTask(void* param)
{
    while(1)
    {
        // The task running lv_timer_handler should have lower priority than that running `lv_tick_inc`
        lv_timer_handler();
        vTaskDelay(OSD_IsFast() ? 1 : pdMS_TO_TICKS(30));
    }
}

// LVGL draw buffer: one 16-row strip (5 KB). A strip goes to the FPGA in well
// under a millisecond, so a second buffer isn't worth its RAM here.
static lv_color_t *buffy;

static void send_lines(spi_device_handle_t spi, int ypos, uint16_t *linedata)
{
    esp_err_t ret;

    if (!CartBulk_DisplayTransferBegin())
    {
        lv_disp_flush_ready(&disp_drv);
        return;
    }

    // Descriptors must stay alive until CartBulk_DisplayTransferBegin reaps
    // them at the start of the next strip.
    static spi_transaction_t trans[OSD_TX_PER_STRIP];
    const uint32_t BaseAddr = (uint32_t)ypos * 160u * 2u;

    PendingDisplayTx = OSD_TX_PER_STRIP;
    for (int x = 0; x < OSD_TX_PER_STRIP; x++) {
        memset(&trans[x], 0, sizeof(spi_transaction_t));
        trans[x].tx_buffer = (const uint8_t *)linedata + x * (BYTESPERXFER);
        trans[x].length = (BYTESPERXFER) * 8;  //Data length, in bits
        trans[x].flags = SPI_TRANS_MODE_QIO;
        trans[x].cmd = 0x400 | 1023;            //write 1 KB
        trans[x].addr = BaseAddr + x * (BYTESPERXFER);
    }

    for (int x = 0; x < OSD_TX_PER_STRIP; x++) {
        ret = spi_device_queue_trans(spi, &trans[x], portMAX_DELAY);
        assert(ret == ESP_OK);
        CartBulk_DisplayTransactionQueued();
    }

    CartBulk_DisplayTransferEnd();
}

static void register_update_callbacks(void)
{
    Brightness_RegisterOnUpdateCb(FPGA_Tx_WriteBrightness);
    PlayerNum_RegisterOnUpdateCb(FPGA_Tx_SendSysCtl);
    SilentMode_RegisterOnUpdateCb(FPGA_Tx_SendSysCtl);
    ColorCorrectLCD_RegisterOnUpdateCb(FPGA_Tx_SendSysCtl);
    ColorCorrectUSB_RegisterOnUpdateCb(FPGA_Tx_SendSysCtl);
    FrameBlend_RegisterOnUpdateCb(FPGA_Tx_SendSysCtl);
    ScreenTransitCtl_RegisterOnUpdateCb(FPGA_Tx_SendSysCtl);
    DPadCtl_RegisterOnUpdateCb(FPGA_Tx_SendSysCtl);
    LowBattIconCtl_RegisterOnUpdateCb(FPGA_Tx_SendSysCtl);
    Button_RegisterOnButtonPokeCb(FPGA_Tx_PokeButtons);
    Style_RegisterOnUpdateCb(FPGA_Tx_WritePaletteStyle);
}

static void persist_storage_init(void)
{
    Settings_Initialize();
    Firmware_Initialize();
    SerialNum_Initialize();
    Button_RegisterCommands();

    const fnSettingApply_t fnApplySetting[kNumSettingKeys] = {
        [kSettingKey_FrameBlend]       = FrameBlend_ApplySetting,
        [kSettingKey_ColorCorrectLCD]  = ColorCorrectLCD_ApplySetting,
        [kSettingKey_ColorCorrectUSB]  = ColorCorrectUSB_ApplySetting,
        [kSettingKey_PlayerNum]        = PlayerNum_ApplySetting,
        [kSettingKey_SilentMode]       = SilentMode_ApplySetting,
        [kSettingKey_Brightness]       = Brightness_ApplySetting,
        [kSettingKey_ScreenTransitCtl] = ScreenTransitCtl_ApplySetting,
        [kSettingKey_DPadCtl]          = DPadCtl_ApplySetting,
        [kSettingKey_LowBattIconCtl]   = LowBattIconCtl_ApplySetting,
        [kSettingKey_PaletteStyleID]   = Style_ApplySetting,
        [kSettingKey_PCBackupMode]     = PCBackupMode_ApplySetting,
        [kSettingKey_Language]         = Language_ApplySetting,
    };

    OSD_Result_t eResult;
    for(SettingKey_t k = kSettingKey_FirstKey; k < kNumSettingKeys; k++)
    {
        SettingValue_t Value = {
            .eType = kSettingDataType_U32,
            .U32 = 0,
        };

        const char* pSettingName = Settings_KeyToName(k);

        // Set up the data type eType for each key
        if ((eResult = Settings_RetrieveDefault(k, &Value)) != kOSD_Result_Ok)
        {
            ESP_LOGE(TAG, "Failed to setup %s with its default, err = %d", pSettingName, eResult);
            continue;
        }

        if ((eResult = Settings_Retrieve(k, &Value.U32)) != kOSD_Result_Ok)
        {
            ESP_LOGE(TAG, "Failed to load setting %s, err = %d. Using default value.", pSettingName, eResult);

            // Create the entry if not existent, or store the default
            if ((eResult = Settings_Update(k, Value.U32)) != kOSD_Result_Ok)
            {
                ESP_LOGE(TAG, "Failed to update setting %s on init, err = %d.", pSettingName, eResult);
            }
        }
        else
        {
            ESP_LOGI(TAG, "Setting loaded, %s = %lu", pSettingName, Value.U32);
        }

        // Send over the setting to the module
        if (fnApplySetting[k] != NULL)
        {
            if ((eResult = fnApplySetting[k](&Value)) != kOSD_Result_Ok)
            {
                ESP_LOGE(TAG, "Failed to apply setting %s to %lu, err = %d.", pSettingName, Value.U32, eResult);
            }
        }
    }
}

static esp_console_repl_t *pRepl = NULL;
static esp_console_repl_config_t ReplConfig = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
static esp_console_dev_uart_config_t ReplHWConfig = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();

void app_main(void)
{
    // Grab the display strip buffer first, while the heap is unfragmented.
    // MALLOC_CAP_DMA keeps it in internal RAM that the SPI DMA can read.
    buffy = heap_caps_malloc(sizeof(lv_color_t) * OSD_STRIP_PIXELS, MALLOC_CAP_DMA | MALLOC_CAP_8BIT);
    assert(buffy != NULL);

    persist_storage_init();
    Mutex_Init();
    ESP_ERROR_CHECK(CartLink_Init());
    ESP_ERROR_CHECK(CartBackup_Init());
    ESP_ERROR_CHECK(RomBrowser_Init());
    ESP_ERROR_CHECK(Home_Init());           // BOOT MENU, before the FPGA link starts
    ESP_ERROR_CHECK(PCBackup_Init());

    // Set up the system management UART to/from the FPGA
    ESP_LOGI(TAG, "Initialize FPGA UART");
    const uart_config_t uart_config = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    uart_driver_install(UART_NUM_1, kFPGA_TxConsts_BufferSize, kFPGA_RxConsts_BufferSize, 0, NULL, 0);
    uart_param_config(UART_NUM_1, &uart_config);
    uart_set_pin(UART_NUM_1, PIN_NUM_UART_TO_FPGA, PIN_NUM_UART_FROM_FPGA, -1, -1);

    gpio_sleep_set_direction(PIN_NUM_UART_FROM_FPGA, GPIO_MODE_INPUT);
    gpio_sleep_set_pull_mode(PIN_NUM_UART_FROM_FPGA, GPIO_PULLUP_ONLY);

    // Task is created earlier than the others to apply the settings ASAP
    xTaskCreate(FPGA_TxTask, "fpga_tx_task", kFPGATxTask_StackDepth, NULL, kFPGATxTask_Priority, FPGA_GetTxTaskHandle());

    // Task is created early in order to recieve fast messages (e.g hotkey palette data)
    // These tasks are started in the "paused" state
    xTaskCreate(FPGA_RxTask, "fpga_rx_task", kFPGARxTask_StackDepth, NULL, kFPGARxTask_Priority, FPGA_GetRxTaskHandle());

    // Let the tasks run for a bit to transmit config data to the FPGA core
    const size_t kTransmitCfgCounts = 6;
    for(size_t i = 0; i < kTransmitCfgCounts; i++)
    {
        FPGA_Tx_SendAll();
        vTaskDelay( pdMS_TO_TICKS(10) );
    }

    ESP_LOGI(TAG, "Initialize SPI Master");

    spi_bus_config_t buscfg={
        .miso_io_num=PIN_NUM_QSPI_MISO,
        .mosi_io_num=PIN_NUM_QSPI_MOSI,
        .sclk_io_num=PIN_NUM_QSPI_CLK,
        .quadwp_io_num=PIN_NUM_QSPI_WP,
        .quadhd_io_num=PIN_NUM_QSPI_HD,
        .max_transfer_sz=(BYTESPERXFER*8)+46,
        .flags=SPICOMMON_BUSFLAG_QUAD | SPICOMMON_BUSFLAG_MASTER
    };
    spi_device_interface_config_t devcfg={
        .clock_speed_hz=40*1000*1000,           //Clock out at 40 MHz
        .input_delay_ns=13,
        .mode=0,                                //SPI mode 0
        .spics_io_num=PIN_NUM_QSPI_CS,
        .queue_size=NUMTRANS,
        .pre_cb=NULL,
        .flags=SPI_DEVICE_HALFDUPLEX,
        .cs_ena_pretrans=3,
        .cs_ena_posttrans=3,
        .command_bits=11,
        .address_bits=32,
        .dummy_bits=3,
        .post_cb=notify_lvgl_flush_ready
    };

    //Initialize the SPI bus
    esp_err_t ret=spi_bus_initialize(VSPI_HOST, &buscfg, SPI_DMA_CH_AUTO);
    ESP_ERROR_CHECK(ret);
    ret=spi_bus_add_device(VSPI_HOST, &devcfg, &spi);
    ESP_ERROR_CHECK(ret);
    ESP_ERROR_CHECK(CartBulk_Init(spi));
    PCBackup_TransportReady();

    ESP_LOGI(TAG, "Initialize LVGL library");
    lv_init();
    // alloc draw buffers used by LVGL
    // it's recommended to choose the size of the draw buffer(s) to be at least 1/10 screen sized
    lv_disp_draw_buf_init(&disp_buf, buffy, NULL, OSD_STRIP_PIXELS);

    ESP_LOGI(TAG, "Register display driver to LVGL");
    lv_disp_drv_init(&disp_drv);
    disp_drv.hor_res = kOSD_Width_px;
    disp_drv.ver_res = kOSD_Height_px;
    // Partial rendering in strips (was direct_mode + full_refresh with a
    // full-screen buffer). gfx.c repaints the whole menu while it is open.
    disp_drv.direct_mode = 0;
    disp_drv.full_refresh = 0;
    disp_drv.rounder_cb = osd_rounder_cb;
    disp_drv.flush_cb = example_lvgl_flush_cb;
    disp_drv.draw_buf = &disp_buf;
    disp = lv_disp_drv_register(&disp_drv);

    //Configuration is completed.

    ESP_LOGI(TAG, "Install LVGL tick timer");
    // Tick interface for LVGL (using esp_timer to generate 2ms periodic event)
    const esp_timer_create_args_t lvgl_tick_timer_args = {
        .callback = &lvgl_tick,
        .name = "lvgl_tick"
    };
    esp_timer_handle_t lvgl_tick_timer = NULL;
    ESP_ERROR_CHECK(esp_timer_create(&lvgl_tick_timer_args, &lvgl_tick_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(lvgl_tick_timer, kLVGL_TickPeriod_us));

    ESP_LOGI(TAG, "Display LVGL animation");
    lv_obj_t *scr = lv_disp_get_scr_act(disp);

    OSD_Initialize();
    OSD_Default_Init(scr);
    register_update_callbacks();

    // Bluetooth headphones + MP3 player. Not fatal: the handheld must keep
    // working as a game console even if audio can't start (e.g. low memory).
    const esp_err_t AudioResult = AudioBackend_Init();
    if (AudioResult != ESP_OK)
    {
        ESP_LOGE(TAG, "Audio features unavailable: %s", esp_err_to_name(AudioResult));
    }

    Gfx_Start(scr);

    // Core 1, one step below the music player (as upstream). At equal
    // priority the menu (up to ~55% of the core with a name scrolling) took
    // turns with the player and the music ran dry; below it, the music always
    // gets what it needs and the menu the rest. (On core 0 the screen froze
    // and faded during an SD game with the menu up: the screen and the SD
    // game share the FPGA link, and the tasks that use it on core 0 can
    // starve a low-priority menu holding it.)
    xTaskCreatePinnedToCore(lvglTimerTask, "lvgl Timer", kTimerTask_StackDepth, NULL, 4, NULL, 1);

    // Prompt to be printed before each line.
    ReplConfig.prompt = "mcu> ";
    ReplConfig.max_cmdline_length = 1024;

    ReplHWConfig.rx_gpio_num = GPIO_NUM_35;
    ReplHWConfig.tx_gpio_num = GPIO_NUM_36;
    ReplHWConfig.baud_rate = PCBackup_GetConsoleBaud();

    ESP_ERROR_CHECK(esp_console_new_repl_uart(&ReplHWConfig, &ReplConfig, &pRepl));
    ESP_ERROR_CHECK(PCBackup_ConfigureConsoleInput());
    esp_console_register_help_command();
    ESP_ERROR_CHECK(SDCard_RegisterConsoleCommand());
    ESP_ERROR_CHECK(FPGA_Rx_RegisterConsoleCommand());
    ESP_ERROR_CHECK(CartBulk_RegisterConsoleCommand());
    ESP_ERROR_CHECK(CartBackup_RegisterConsoleCommand());
    ESP_ERROR_CHECK(VirtualCart_RegisterConsoleCommands());
    ESP_ERROR_CHECK(PCBackup_RegisterConsoleCommand());
    if (AudioResult == ESP_OK)
    {
        (void)AudioBackend_RegisterConsoleCommands();
    }
    // All commands must be registered prior to starting the REPL
    ESP_ERROR_CHECK(esp_console_start_repl(pRepl));
    PCBackup_ConsoleReady();

    vTaskDelay( pdMS_TO_TICKS(2000) );
    xTaskCreate(PwrMgr_Task, "pwr_mgr_task", kSleepTask_StackDepth, NULL, kSleepTask_Priority, NULL);
}
