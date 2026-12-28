/* ChroMagician (PC) mode and HOME: what runs when the mode ends. The real
   pc_backup.c and home.c on a small model of the FPGA. */
#include <assert.h>
#include <stdio.h>
#include "../../main/pc_backup.c"
#include "../../main/home.c"

/* What the FPGA runs: maintenance (PC mode) and the hold stop everything, a
   virtual cartridge replaces the real one, else the real cartridge runs. */
typedef enum { kNone, kIdleRom, kSdGame } Virtual_t;
static Virtual_t Virtual;
static bool Maintenance, Held, MenuOpen, CartridgeAllowed;
static bool FailStop, FailExit, FailLoad;
static PCBackupModeState_t Mode;
static uint8_t SavedBootMenu;
static esp_reset_reason_t Reason = ESP_RST_POWERON;
static const HomeUIBackend_t *pBackend;

static bool CartridgeRuns(void) { return Virtual == kNone && !Maintenance && !Held; }
static void Check(void) { assert(CartridgeAllowed || !CartridgeRuns()); }

/* Tasks run when the test says so. */
static void (*Tasks[4])(void *);
static int NumTasks;
static bool FailTask;
int xTaskCreate(void (*fn)(void *), const char *name, unsigned stack, void *arg, unsigned priority, TaskHandle_t *out) {
    if (FailTask) return 0;
    assert(NumTasks < 4); Tasks[NumTasks++] = fn; if (out) *out = (void *)1; return pdPASS;
}
static void RunTasks(void) {
    while (NumTasks > 0) {
        void (*fn)(void *) = Tasks[0];
        for (int i = 1; i < NumTasks; ++i) Tasks[i - 1] = Tasks[i];
        --NumTasks; fn(NULL); Check();
    }
}
void vTaskDelay(TickType_t t) { Check(); }
void vTaskDelete(TaskHandle_t t) {}
void xTaskNotifyGive(TaskHandle_t t) {}
uint32_t ulTaskNotifyTake(int clear, TickType_t t) { return 0; }
SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *p) { return p; }
int xSemaphoreTake(SemaphoreHandle_t p, TickType_t t) { return pdTRUE; }
int xSemaphoreGive(SemaphoreHandle_t p) { return pdTRUE; }

PCBackupModeState_t PCBackupMode_GetState(void) { return Mode; }
void PCBackupMode_RegisterOnUpdateCb(fnOnUpdateCb_t cb) {}
void FPGA_Tx_SendSysCtl(void) {}
esp_err_t FPGA_Tx_PulseButtons(uint16_t b) { return ESP_OK; }
void PwrMgr_InhibitSleep(void) {}
void PwrMgr_AllowSleep(void) {}
uint16_t Button_GetHeld(void) { return 0; }
void SoundFx_ResetGame(void) {}
bool AudioUI_IsLocked(void) { return false; }
void HomeUI_RegisterBackend(const HomeUIBackend_t *p) { pBackend = p; }
esp_err_t RomBrowser_CloseMenu(void) { MenuOpen = false; return ESP_OK; }
bool AudioBackend_IsGameHeld(void) { return Held; }
void AudioBackend_SetGameHeld(bool h) { Held = h; }
void AudioBackend_SetBootHeld(bool h) { Held = h; }
void AudioBackend_SetGameSilenced(bool s) {}
void AudioBackend_SetGbModeBoot(bool s) {}
bool AudioBackend_CanBootGbMode(void) { return true; }
bool VirtualCart_IsActive(void) { return Virtual != kNone; }
bool VirtualCart_IsBusy(void) { return false; }
esp_err_t VirtualCart_Stop(void) { if (FailStop) return ESP_FAIL; Virtual = kNone; return ESP_OK; }
esp_err_t VirtualCart_StartBuiltIn(const uint8_t *p, size_t n) {
    if (PCBackup_IsEnabled() || Maintenance) return ESP_ERR_INVALID_STATE;
    assert(p == kHomeRom && n == sizeof(kHomeRom));
    if (!FailLoad) Virtual = kIdleRom;
    return ESP_OK;
}
bool CartBackup_IsPCModeActive(void) { return Maintenance; }
esp_err_t CartBackup_SetPCMode(bool on) {
    if (!on && FailExit) return ESP_FAIL;
    Maintenance = on; Check(); return ESP_OK;
}
esp_reset_reason_t esp_reset_reason(void) { return Reason; }
esp_err_t nvs_open(const char *n, int m, nvs_handle_t *h) { return ESP_OK; }
esp_err_t nvs_get_u8(nvs_handle_t h, const char *k, uint8_t *v) { *v = SavedBootMenu; return ESP_OK; }
esp_err_t nvs_set_u8(nvs_handle_t h, const char *k, uint8_t v) { SavedBootMenu = v; return ESP_OK; }
esp_err_t nvs_commit(nvs_handle_t h) { return ESP_OK; }
void nvs_close(nvs_handle_t h) {}

/* Not reached here. */
esp_err_t uart_wait_tx_done(int n, TickType_t t) { return ESP_OK; }
esp_err_t uart_param_config(int n, const uart_config_t *c) { return ESP_OK; }
esp_err_t uart_flush_input(int n) { return ESP_OK; }

/* One round of the mode's task. */
static void Step(void) {
    if (!ModeApplied || AppliedEnabled != PCBackup_IsEnabled()) (void)ApplyModeLocked();
    else if (PCBackup_IsEnabled()) (void)CartBackup_SetPCMode(true);
    Check();
}
static void Boot(bool BootMenuOn, bool ModeOn, esp_reset_reason_t Why) {
    Virtual = kNone; Maintenance = Held = false; NumTasks = 0;
    FailStop = FailExit = FailLoad = FailTask = false;
    BootMenu = IdleActive = Busy = ReturnHome = false;
    ModeApplied = AppliedEnabled = false; SleepInhibited = false;
    SavedBootMenu = BootMenuOn; Mode = ModeOn ? kPCBackupModeState_On : kPCBackupModeState_Off;
    Reason = Why; CartridgeAllowed = true;
    assert(Home_Init() == ESP_OK); TransportReady = true;
}
static void StartSd(void) { Home_BeforeGameStart(); Virtual = kSdGame; }
static void ModeOn(void) { Mode = kPCBackupModeState_On; Step(); assert(Maintenance && Virtual == kNone); }
static void ModeOff(void) { Mode = kPCBackupModeState_Off; Step(); }
/* A file transfer lets go of the bus for a moment. */
static void Transfer(void) { CartBackup_SetPCMode(false); Check(); Step(); assert(Maintenance); }
static void AtHome(void) { assert(Virtual == kIdleRom && !Held && !Maintenance && Home_IsGameRunning() == false && !Busy && !ReturnHome && NumTasks == 0); }

int main(void) {
    /* BOOT MENU on: from HOME, from an SD game, from the cartridge. */
    Boot(true, false, ESP_RST_POWERON); CartridgeAllowed = false; Step(); RunTasks(); AtHome();
    ModeOn(); Transfer(); ModeOff(); RunTasks(); AtHome();
    ModeOn(); ModeOff(); RunTasks(); AtHome();                      /* and again */
    StartSd(); ModeOn(); Transfer(); ModeOff(); RunTasks(); AtHome();
    CartridgeAllowed = true; pBackend->PlayCartridge(); RunTasks(); assert(CartridgeRuns() && Home_CanExitGame());
    ModeOn(); CartridgeAllowed = false; Transfer(); ModeOff(); RunTasks(); AtHome();

    /* Leaving fails at first: tried again, the cartridge never starts. */
    ModeOn(); FailExit = true; ModeOff(); Step(); assert(Maintenance && NumTasks == 0);
    FailExit = false; Step(); RunTasks(); AtHome();
    /* Off and on again quickly. */
    ModeOn(); ModeOff(); ModeOn(); RunTasks(); assert(Maintenance && Virtual == kNone);
    ModeOff(); RunTasks(); AtHome();

    /* The mode was left on over a restart; also switched off at once. */
    for (int Why = 0; Why < 2; ++Why) {
        Boot(true, true, Why ? ESP_RST_PANIC : ESP_RST_POWERON); Step(); CartridgeAllowed = false;
        RunTasks(); assert(Maintenance); Transfer(); ModeOff(); RunTasks(); AtHome();
        Boot(true, true, Why ? ESP_RST_PANIC : ESP_RST_POWERON); Step(); CartridgeAllowed = false;
        ModeOff(); RunTasks(); AtHome();
    }

    /* BOOT MENU off: the cartridge comes back if it was running, HOME if an SD game or HOME was. */
    Boot(false, false, ESP_RST_POWERON); Step(); assert(CartridgeRuns() && NumTasks == 0);
    ModeOn(); ModeOff(); assert(CartridgeRuns() && NumTasks == 0 && !Held);
    StartSd(); ModeOn(); CartridgeAllowed = false; ModeOff(); RunTasks(); AtHome();
    ModeOn(); ModeOff(); RunTasks(); AtHome();

    /* An SD game that can't be saved keeps running. */
    StartSd(); FailStop = true; Mode = kPCBackupModeState_On; Step(); assert(Virtual == kSdGame && !Maintenance && !Held);
    ModeOff(); RunTasks(); assert(Virtual == kSdGame && !Held && Home_CanExitGame() && !ReturnHome);
    FailStop = false;

    /* HOME can't start: the cartridge, never a stuck hold. */
    ModeOn(); FailLoad = true; CartridgeAllowed = true; ModeOff(); RunTasks(); assert(CartridgeRuns());
    FailLoad = false; StartSd(); ModeOn(); FailTask = true; ModeOff(); assert(CartridgeRuns() && !ReturnHome);
    puts("PASS: HOME comes back after ChroMagician mode, never the cartridge by itself");
    return 0;
}
